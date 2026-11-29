#include <csignal>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <vector>

#include "daemon.hpp"
#include "pw/log.hpp"
#include "pw/os/proc.hpp"

namespace pw {
namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;

bool safe_pid(int32_t pid) {
    return pid > 1 && pid != static_cast<int32_t>(getpid()) &&
           pid != static_cast<int32_t>(getppid());
}

void signal_session(const Session& s, int sig) {
    const bool can_group = s.pgid > 1 && s.pgid != static_cast<int32_t>(getpgrp()) &&
                           s.pgid != static_cast<int32_t>(getpid());
    if (can_group && kill(-s.pgid, sig) != 0 && errno == EPERM)
        PW_LOG(LogLevel::Warn, "enforce", s.project.c_str(), "EPERM",
               "group %d refuses signal %d", s.pgid, sig);

    for (const auto& m : s.members) {
        if (!safe_pid(m.pid)) continue;
        if (kill(m.pid, sig) != 0 && errno == EPERM)
            // Lab 5: EPERM means another uid owns it - log it and skip.
            PW_LOG(LogLevel::Warn, "enforce", s.project.c_str(), "EPERM",
                   "pid %d not ours, skipped", m.pid);
    }
}

void terminate_session(DaemonState& st, const Session& s) {
    auto snap = snapshot();
    std::vector<Member> live;
    if (snap.ok()) {
        for (const auto& m : s.members) {
            if (!safe_pid(m.pid)) continue;
            if (identity_alive(snap.value(), m.pid, m.start_sec, m.start_usec))
                live.push_back(m);
        }
    }

    // Lab 5: SIGTERM, then SIGCONT so stopped members can act on it.
    signal_session(s, SIGTERM);
    signal_session(s, SIGCONT);
    PW_LOG(LogLevel::Warn, "enforce", s.project.c_str(), "SIGTERM",
           "session %d: %zu members (pgid %d)", s.id, live.size(), s.pgid);

    const uint64_t grace =
        static_cast<uint64_t>(std::max(st.cfg.grace_ms, 0)) * 1000ull;
    const uint64_t deadline = now_usec() + grace;
    while (now_usec() < deadline) {
        auto now_snap = snapshot();
        if (!now_snap.ok()) break;
        bool any_alive = false;
        for (const auto& m : live)
            if (identity_alive(now_snap.value(), m.pid, m.start_sec, m.start_usec))
                any_alive = true;
        if (!any_alive) break;
        sleep_ms(static_cast<int>(std::max(st.cfg.poll_ms, 50)));
    }

    // Re-verify before SIGKILL. Escapees are signalled individually; the
    // group is signalled only while a verified member still belongs to it.
    auto final_snap = snapshot();
    bool group_alive = false;
    if (final_snap.ok()) {
        for (const auto& m : live) {
            if (!identity_alive(final_snap.value(), m.pid, m.start_sec, m.start_usec))
                continue;
            kill(m.pid, SIGKILL);
            if (s.pgid > 1 && m.pgid == s.pgid) group_alive = true;
        }
    }
    if (group_alive && s.pgid > 1 && s.pgid != static_cast<int32_t>(getpgrp()))
        kill(-s.pgid, SIGKILL);
    PW_LOG(LogLevel::Warn, "enforce", s.project.c_str(), "SIGKILL",
           "session %d after %d ms", s.id, st.cfg.grace_ms);
}

void renice_session(const Session& s, int nice_value) {
    // Lab 3: the whole workload group, then each member (escapees included).
    if (s.pgid > 1 && s.pgid != static_cast<int32_t>(getpgrp()))
        setpriority(PRIO_PGRP, static_cast<id_t>(s.pgid), nice_value);
    for (const auto& m : s.members) {
        if (!safe_pid(m.pid)) continue;
        setpriority(PRIO_PROCESS, static_cast<id_t>(m.pid), nice_value);
    }
}

}  // namespace

void enqueue_locked(DaemonState& st, Job job) {
    st.jobs.push_back(std::move(job));
    st.job_cv.signal();
}

void execute_job(DaemonState& st, Job& job) {
    if (job.kind == Job::Kind::Cleanup) {
        run_cleanup(st, job.plan);
        return;
    }

    Session copy;
    {
        LockGuard guard(st.mu);
        const Session* s = find_session(st, job.sess_id);
        if (s == nullptr) return;
        copy = *s;
    }

    switch (job.kind) {
        case Job::Kind::Terminate: {
            uint64_t footprint = 0;
            for (const auto& m : copy.members) footprint += m.footprint;
            const auto mem_before = mem_sample();

            terminate_session(st, copy);
            {
                LockGuard guard(st.mu);
                Session* s = find_session(st, job.sess_id);
                if (s != nullptr) {
                    s->state = SessionState::Done;
                    s->owner_pid = 0;
                    s->pausable = false;
                    sync_registry_locked(st);
                }
            }

            // Phase 10: report the footprint before termination and the change
            // in used RAM five seconds later as an estimate (never faked).
            if (mem_before.ok()) {
                sleep_ms(5000);
                const auto mem_after = mem_sample();
                if (mem_after.ok()) {
                    const double freed =
                        (static_cast<double>(mem_before.value().used) -
                         static_cast<double>(mem_after.value().used)) / kGiB;
                    PW_LOG(LogLevel::Info, "enforce", copy.project.c_str(), "freed",
                           "footprint %.1f MB, ≈ %.1f GB (estimate)",
                           static_cast<double>(footprint) / (1024.0 * 1024.0), freed);
                }
            }
            break;
        }
        case Job::Kind::Pause:
            signal_session(copy, SIGSTOP);
            PW_LOG(LogLevel::Info, "enforce", copy.project.c_str(), "SIGSTOP",
                   "session %d paused", copy.id);
            break;
        case Job::Kind::Resume:
            signal_session(copy, SIGCONT);
            PW_LOG(LogLevel::Info, "enforce", copy.project.c_str(), "SIGCONT",
                   "session %d resumed", copy.id);
            break;
        case Job::Kind::Renice:
            renice_session(copy, job.nice_value);
            PW_LOG(LogLevel::Info, "enforce", copy.project.c_str(), "renice",
                   "session %d nice=%d", copy.id, job.nice_value);
            break;
        case Job::Kind::Cleanup:
            break;
    }
}

void* enforcer_main(void* arg) {
    auto& st = *static_cast<DaemonState*>(arg);
    while (true) {
        Job job;
        {
            LockGuard guard(st.mu);
            while (st.jobs.empty() && !st.stop) st.job_cv.wait(st.mu);
            if (st.stop) break;
            job = std::move(st.jobs.front());
            st.jobs.pop_front();
        }
        execute_job(st, job);
    }
    return nullptr;
}

}  // namespace pw
