#include <dirent.h>
#include <libproc.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "daemon.hpp"
#include "pw/log.hpp"
#include "pw/os/fsize.hpp"
#include "pw/os/pipe.hpp"
#include "pw/os/ports.hpp"
#include "pw/os/proc.hpp"

namespace pw {
namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;

bool safe_pid(int32_t pid) {
    return pid > 1 && pid != static_cast<int32_t>(getpid()) &&
           pid != static_cast<int32_t>(getppid());
}

bool remove_recursive(const std::string& path) {
    DIR* dir = opendir(path.c_str());
    if (dir == nullptr) return false;

    bool ok = true;
    while (struct dirent* ent = readdir(dir)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        const std::string child = path + "/" + name;

        struct stat st {};
        if (lstat(child.c_str(), &st) != 0) {
            ok = false;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (!remove_recursive(child)) ok = false;
            if (rmdir(child.c_str()) != 0) ok = false;
        } else if (unlink(child.c_str()) != 0) {
            ok = false;  // symlinks are unlinked, never followed
        }
    }
    closedir(dir);
    return ok;
}

bool remove_tree_safe(const std::string& path, const std::string& home) {
    char resolved[PATH_MAX] = {};
    char resolved_home[PATH_MAX] = {};
    if (realpath(path.c_str(), resolved) == nullptr) return false;
    // Resolve the home too before the prefix check: $HOME can sit under a
    // symlinked prefix (macOS exposes TMPDIR as /var -> /private/var), and
    // comparing a resolved path against an unresolved home would refuse
    // every otherwise-safe delete. Invariant: only paths inside the real
    // home directory are ever removed.
    if (realpath(home.c_str(), resolved_home) == nullptr) return false;
    const std::string r(resolved);
    const std::string h(resolved_home);
    if (r.size() <= h.size() || r.compare(0, h.size(), h) != 0 || r[h.size()] != '/')
        return false;
    if (!remove_recursive(r)) return false;
    return rmdir(r.c_str()) == 0;
}

int run_shell(const std::string& command, std::string& output) {
    auto pipe_r = Pipe::create();
    if (!pipe_r.ok()) return -1;

    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        pipe_r.value().close_read();
        dup2(pipe_r.value().write_fd(), STDOUT_FILENO);
        dup2(pipe_r.value().write_fd(), STDERR_FILENO);
        pipe_r.value().close_write();
        execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }

    pipe_r.value().close_write();
    char buf[1024];
    for (;;) {
        auto got = pipe_r.value().read_some(buf, sizeof(buf));
        if (!got.ok() || got.value() == 0) break;
        const std::size_t room = 4096 - output.size();
        if (room > 0) output.append(buf, std::min(got.value(), room));
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}

bool terminate_refs(DaemonState& st, const std::vector<ProcRef>& refs, bool whole_session) {
    auto snap = snapshot();
    if (!snap.ok()) return false;

    std::vector<ProcRef> live;
    std::vector<int32_t> pgids;
    for (const auto& ref : refs) {
        if (!safe_pid(ref.pid)) continue;
        // Identity = (pid, start time). Without a stored start time we cannot
        // prove the pid is still the same process, so skip it.
        if (ref.start_sec == 0) continue;
        if (!identity_alive(snap.value(), ref.pid, ref.start_sec, ref.start_usec)) continue;

        live.push_back(ref);
        const ProcInfo* p = find_proc(snap.value(), ref.pid);
        if (whole_session && p != nullptr && p->pgid > 1 &&
            p->pgid != static_cast<int32_t>(getpgrp()))
            pgids.push_back(p->pgid);
    }
    if (live.empty()) return true;

    // Lab 5: SIGTERM, then SIGCONT so a stopped process can act on it.
    // EPERM means the pid is another uid's - log it and skip (invariant 7).
    auto send = [&](int32_t pid, int sig, bool group) {
        if (kill(group ? -pid : pid, sig) != 0 && errno == EPERM)
            PW_LOG(LogLevel::Warn, "cleanup", "-", "EPERM", "%s %d not ours, skipped",
                   group ? "group" : "pid", pid);
    };
    for (int32_t pgid : pgids) send(pgid, SIGTERM, true);
    for (const auto& ref : live) send(ref.pid, SIGTERM, false);
    for (int32_t pgid : pgids) send(pgid, SIGCONT, true);
    for (const auto& ref : live) send(ref.pid, SIGCONT, false);

    const uint64_t grace =
        static_cast<uint64_t>(std::max(st.cfg.grace_ms, 0)) * 1000ull;
    const uint64_t deadline = now_usec() + grace;
    while (now_usec() < deadline) {
        auto now_snap = snapshot();
        if (!now_snap.ok()) break;
        bool any_alive = false;
        for (const auto& ref : live)
            if (identity_alive(now_snap.value(), ref.pid, ref.start_sec, ref.start_usec))
                any_alive = true;
        if (!any_alive) break;
        sleep_ms(static_cast<int>(std::max(st.cfg.poll_ms, 50)));
    }

    // Re-verify identity before SIGKILL: a reused pid must never be hit.
    auto final_snap = snapshot();
    if (!final_snap.ok()) return true;
    for (const auto& ref : live) {
        if (identity_alive(final_snap.value(), ref.pid, ref.start_sec, ref.start_usec))
            send(ref.pid, SIGKILL, false);
    }
    return true;
}

void set_item_status(DaemonState& st, std::size_t index, ItemStatus status) {
    LockGuard guard(st.mu);
    if (index >= st.table->cleanup.count) return;
    status_begin_write(st.table);
    st.table->cleanup.items[index].status = static_cast<uint8_t>(status);
    status_end_write(st.table);
}

}  // namespace

std::vector<CacheInfo> measure_caches(const Config& cfg, const std::string& project_dir) {
    (void)cfg;
    const std::string home = home_dir();

    struct Candidate {
        std::string label;
        std::string path;
        std::string command;
    };
    std::vector<Candidate> candidates = {
        {"npm", home + "/.npm/_cacache", "npm cache clean --force"},
        {"pnpm", home + "/Library/pnpm/store", "pnpm store prune"},
        {"bun", home + "/.bun/install/cache", "bun pm cache rm"},
        // Verified per machine (DEV-004): Biome's CLI uses the dev.biomejs.biome
        // bundle id, so the cache lives at dev.biomejs.biome, not com.biomejs.biome.
        {"biome", home + "/Library/Caches/dev.biomejs.biome", ""},
    };

    auto expand = [&](const std::string& p) {
        if (!p.empty() && p[0] == '~') return home + p.substr(1);
        return p;
    };
    auto load_rules = [&](const std::string& path) {
        std::ifstream in(path);
        if (!in) return;
        try {
            const auto j = nlohmann::json::parse(in);
            auto it = j.find("caches");
            if (it == j.end() || !it->is_array()) return;
            std::vector<Candidate> parsed;
            for (const auto& e : *it) {
                Candidate c;
                c.label = e.value("label", std::string());
                c.path = expand(e.value("path", std::string()));
                c.command = e.value("command", std::string());
                if (!c.label.empty()) parsed.push_back(std::move(c));
            }
            if (!parsed.empty()) candidates = std::move(parsed);
        } catch (const std::exception&) {
            // A malformed rules file falls back to the built-in paths.
        }
    };
    load_rules(procwarden_home() + "/cleanup-rules.json");
    if (!project_dir.empty()) load_rules(project_dir + "/.procwarden/cleanup-rules.json");

    // pnpm keeps its store wherever the user configured it.
    for (auto& c : candidates) {
        if (c.label != "pnpm") continue;
        std::string out;
        if (run_shell("pnpm store path 2>/dev/null", out) == 0) {
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
                out.pop_back();
            if (!out.empty()) c.path = out;
        }
    }

    std::vector<CacheInfo> result;
    for (const auto& c : candidates) {
        if (c.path.empty()) continue;
        auto size = dir_size(c.path);
        if (!size.ok() || size.value() == 0) continue;
        result.push_back(CacheInfo{c.label, c.path, size.value(), c.command});
    }
    return result;
}

CleanupInput build_cleanup_input(DaemonState& st, bool include_ram, bool include_disk) {
    CleanupInput in;
    std::map<int32_t, SessionState> states;
    std::string project_dir;
    {
        LockGuard guard(st.mu);
        in.sessions = st.sessions;
        in.include = st.cfg.cleanup_include;
        for (const auto& s : st.sessions) {
            states[s.id] = s.state;
            if (project_dir.empty() && !s.project_path.empty()) project_dir = s.project_path;
        }
    }
    in.include_ram = include_ram;
    in.include_disk = include_disk;

    auto snap = snapshot();
    auto ports = listening_ports();
    if (ports.ok()) {
        for (const auto& p : ports.value()) {
            PortInfo info;
            info.port = p.port;
            info.pid = p.pid;
            for (const auto& s : in.sessions)
                for (const auto& m : s.members)
                    if (m.pid == p.pid) {
                        info.sess_id = s.id;
                        info.project = s.project;
                    }

            // Never unmanaged: only registered sessions in OWNER_LOST are
            // leftover-server candidates.
            if (info.sess_id == 0) continue;
            const auto state = states.find(info.sess_id);
            if (state == states.end() || state->second != SessionState::OwnerLost) continue;
            info.leftover = true;

            if (snap.ok())
                for (const auto& proc : snap.value().procs)
                    if (proc.pid == p.pid) info.bytes = proc.footprint;
            in.ports.push_back(std::move(info));
        }
    }

    in.caches = measure_caches(st.cfg, project_dir);

    // Stray Biome linter processes (Phase 11): proposed only when the user's
    // cleanup manifest (cleanup-rules.json) exists on this machine - without
    // it there is no machine-verified cleanup configuration (DEV-004), so we
    // never even plan to stop processes. Candidates are narrowed by comm
    // first (free: it comes from the snapshot), argv/exe are read only for
    // those few rows; the yes/no decision is the pure
    // pw::is_stray_biome_process() in the planner.
    auto rules_exist = [](const std::string& path) {
        std::ifstream in(path);
        return static_cast<bool>(in);
    };
    bool rules_present = rules_exist(procwarden_home() + "/cleanup-rules.json");
    if (!rules_present && !project_dir.empty())
        rules_present = rules_exist(project_dir + "/.procwarden/cleanup-rules.json");
    const bool want_biome =
        std::find(in.include.begin(), in.include.end(), "biome") != in.include.end();
    if (include_ram && want_biome && rules_present && snap.ok()) {
        for (const auto& proc : snap.value().procs) {
            if (std::strcmp(proc.comm, "biome") != 0) continue;
            auto argv = cmdline_env(proc.pid, proc.start_sec, proc.start_usec);
            if (!argv.ok() || argv.value().argv.empty()) continue;

            StrayProc stray;
            stray.pid = proc.pid;
            stray.start_sec = proc.start_sec;
            stray.start_usec = proc.start_usec;
            stray.footprint = proc.footprint;
            stray.argv = std::move(argv.value().argv);
            char path[PROC_PIDPATHINFO_MAXSIZE] = {};
            stray.exe = proc_pidpath(proc.pid, path, sizeof(path)) > 0
                            ? std::string(path)
                            : stray.argv[0];
            auto cwd = cwd_of(proc.pid);
            if (cwd.ok()) stray.cwd = cwd.value();
            in.strays.push_back(std::move(stray));
        }
    }
    return in;
}

void run_cleanup(DaemonState& st, const CleanupPlan& plan) {
    auto mem_before = mem_sample();
    {
        LockGuard guard(st.mu);
        status_begin_write(st.table);
        st.table->cleanup.state = static_cast<uint8_t>(CleanupState::Clearing);
        status_end_write(st.table);
    }

    bool all_ok = true;
    bool any_ram = false;
    bool any_disk = false;
    uint64_t disk_freed = 0;
    for (std::size_t i = 0; i < plan.items.size(); ++i) {
        const CleanupItem& item = plan.items[i];
        set_item_status(st, i, ItemStatus::Clearing);

        bool ok = false;
        if (item.kind == ItemKind::Ram) {
            any_ram = true;
            // Phase 10/11: report the summed footprint of the processes this
            // item stops *before* terminating them (item.bytes is the plan's
            // stated footprint).
            if (!item.pids.empty())
                PW_LOG(LogLevel::Info, "cleanup", item.label.c_str(), "stopping",
                       "%zu processes, ≈ %.1f MB footprint", item.pids.size(),
                       static_cast<double>(item.bytes) / (1024.0 * 1024.0));
            ok = terminate_refs(st, item.pids, item.whole_session);
        } else if (!item.command.empty()) {
            any_disk = true;
            const uint64_t before = dir_size(item.detail).value_or(0);
            std::string output;
            ok = run_shell(item.command, output) == 0;
            if (!output.empty())
                PW_LOG(LogLevel::Info, "cleanup", item.label.c_str(), "command", "%s",
                       output.substr(0, 200).c_str());
            if (ok) {
                const uint64_t after = dir_size(item.detail).value_or(0);
                const uint64_t freed = before > after ? before - after : 0;
                disk_freed += freed;
                PW_LOG(LogLevel::Info, "cleanup", item.label.c_str(), "disk",
                       "≈ %.2f GB disk freed", static_cast<double>(freed) / kGiB);
            }
        } else {
            any_disk = true;
            const uint64_t before = dir_size(item.detail).value_or(0);
            ok = remove_tree_safe(item.detail, home_dir());
            if (ok) {
                // The directory itself is gone: everything it held was freed.
                disk_freed += before;
                PW_LOG(LogLevel::Info, "cleanup", item.label.c_str(), "disk",
                       "≈ %.2f GB disk freed", static_cast<double>(before) / kGiB);
            }
        }

        all_ok = all_ok && ok;
        set_item_status(st, i, ok ? ItemStatus::Freed : ItemStatus::Failed);
        PW_LOG(ok ? LogLevel::Info : LogLevel::Warn, "cleanup", item.label.c_str(),
               ok ? "freed" : "failed", "%llu bytes",
               static_cast<unsigned long long>(item.bytes));
    }

    {
        LockGuard guard(st.mu);
        status_begin_write(st.table);
        st.table->cleanup.state =
            static_cast<uint8_t>(all_ok ? CleanupState::Freed : CleanupState::Failed);
        status_end_write(st.table);
        st.pending = PendingPlan{};
    }
    PW_LOG(all_ok ? LogLevel::Info : LogLevel::Warn, "cleanup", "-", "done", "%s",
           plan_summary(plan).c_str());

    // Phase 11: report the totals. Disk is the measured change in directory
    // size summed over the items above; RAM is the measured change in used
    // RAM five seconds later (an estimate, never faked).
    if (any_disk)
        PW_LOG(LogLevel::Info, "cleanup", "-", "freed", "≈ %.2f GB disk freed",
               static_cast<double>(disk_freed) / kGiB);

    // Phase 10: report the footprint before termination and the measured
    // change in used RAM five seconds later (an estimate, never faked).
    if (any_ram && mem_before.ok()) {
        sleep_ms(5000);
        auto mem_after = mem_sample();
        if (mem_after.ok()) {
            const double before_gb = static_cast<double>(mem_before.value().used) / kGiB;
            const double after_gb = static_cast<double>(mem_after.value().used) / kGiB;
            PW_LOG(LogLevel::Info, "cleanup", "-", "freed",
                   "≈ %.1f GB (estimate, used %.1f -> %.1f GB)", before_gb - after_gb,
                   before_gb, after_gb);
        }
    }
}

}  // namespace pw
