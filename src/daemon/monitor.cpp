#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "daemon.hpp"
#include "pw/core/membership.hpp"
#include "pw/log.hpp"
#include "pw/os/proc.hpp"

namespace pw {
namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
constexpr int kHistoryCap = 14 * 8640;  // 10 s samples over 14 days

// AppleScript string literal: backslash and double quote are escaped. Only
// used when `procwarden set notify on` is set.
std::string applescript_quote(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    return out;
}

// Single-quote for /bin/sh, so a project name with $, ` or ' cannot be
// executed by the shell that carries the notification.
std::string shell_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'')
            out += "'\\''";
        else
            out += c;
    }
    out += '\'';
    return out;
}

// Which notifier exists here? Checked once: osascript (macOS), then
// terminal-notifier, then none - and we say so in the log instead of
// pretending the notification went out.
int notifier_kind() {
    static const int kind = [] {
        if (std::system("command -v osascript >/dev/null 2>&1") == 0) return 1;
        if (std::system("command -v terminal-notifier >/dev/null 2>&1") == 0) return 2;
        return 0;
    }();
    return kind;
}

// A desktop notification, run in the background: the monitor must never block
// on a user-facing helper. With no notifier installed the message is logged
// instead of dropped silently.
void desktop_notify(const std::string& title, const std::string& body) {
    const int kind = notifier_kind();
    if (kind == 0) {
        PW_LOG(LogLevel::Warn, "notify", "-", "-", "no notifier installed: %s - %s",
               title.c_str(), body.c_str());
        return;
    }
    const std::string cmd =
        kind == 1
            ? "osascript -e " +
                  shell_quote("display notification \"" + applescript_quote(body) +
                              "\" with title \"" + applescript_quote(title) + "\"") +
                  " >/dev/null 2>&1 &"
            : "terminal-notifier -title " + shell_quote(title) + " -message " +
                  shell_quote(body) + " >/dev/null 2>&1 &";
    (void)std::system(cmd.c_str());
}

uint64_t bucket_of(uint64_t usec) {
    const time_t sec = static_cast<time_t>(usec / 1000000ull);
    struct tm tm {};
    localtime_r(&sec, &tm);
    return static_cast<uint64_t>(tm.tm_wday) * 24ull + static_cast<uint64_t>(tm.tm_hour);
}

std::string date_of(uint64_t usec) {
    const time_t sec = static_cast<time_t>(usec / 1000000ull);
    struct tm tm {};
    localtime_r(&sec, &tm);
    char buf[16] = {};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}

void append_line(const std::string& path, const std::string& line) {
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    std::ofstream out(path, std::ios::app);
    if (out) out << line << "\n";
}

PhaseRules default_rules() {
    PhaseRules r;
    r.rules.push_back({"opencode.*(plan|Plan)|--phase[= ]?Plan", Phase::Plan});
    r.rules.push_back(
        {"tsc|vite build|next build|webpack|esbuild|--phase[= ]?Build", Phase::Build});
    r.rules.push_back(
        {"bun test|vitest|jest|pytest|pw-sim|--phase[= ]?Test", Phase::Test});
    r.rules.push_back({"review|git diff|--phase[= ]?Review", Phase::Review});
    return r;
}

}  // namespace

PhaseRules rules_for_project(const std::string& project_path) {
    if (!project_path.empty()) {
        std::ifstream in(project_path + "/.procwarden/cleanup-rules.json");
        if (in) {
            try {
                nlohmann::json j;
                in >> j;
                auto it = j.find("phase_rules");
                if (it != j.end() && it->is_array()) {
                    PhaseRules r;
                    for (const auto& e : *it) {
                        const std::string pattern = e.value("pattern", std::string());
                        const Phase phase = phase_from_tag(e.value("phase", std::string()));
                        if (!pattern.empty() && phase != Phase::None)
                            r.rules.push_back({pattern, phase});
                    }
                    if (!r.rules.empty()) return r;
                }
            } catch (const std::exception&) {
                // Fall through to the defaults.
            }
        }
    }
    return default_rules();
}

void load_history(DaemonState& st) {
    std::error_code ec;
    std::filesystem::create_directories(st.history_dir, ec);
    if (ec) return;

    // The brief keeps 30 days of history; prune older files on startup.
    const std::string cutoff = date_of(
        static_cast<uint64_t>(std::time(nullptr)) * 1000000ull -
        static_cast<uint64_t>(std::max(st.cfg.history_days, 1)) * 86400ull * 1000000ull);

    std::vector<std::string> files;
    for (const auto& entry : std::filesystem::directory_iterator(st.history_dir, ec)) {
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().string();
        if (name.size() <= 6 || name.compare(name.size() - 6, 6, ".jsonl") != 0) continue;
        if (name < cutoff) {
            std::filesystem::remove(entry.path(), ec);
            continue;
        }
        files.push_back(entry.path().string());
    }
    std::sort(files.begin(), files.end());
    const std::size_t keep = static_cast<std::size_t>(std::max(st.cfg.baseline_days, 1));
    if (files.size() > keep) files.erase(files.begin(), files.end() - keep);

    for (const auto& file : files) {
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line)) {
            try {
                const auto j = nlohmann::json::parse(line);
                const double used = j.value("used_gb", 0.0);
                const uint64_t t = static_cast<uint64_t>(j.value("t", 0.0) * 1e6);
                if (t == 0 || used <= 0.0) continue;

                auto it = j.find("sessions");
                bool active = false;
                if (it != j.end() && it->is_array()) {
                    for (const auto& s : *it) {
                        // Older lines have no "members"; treat any listed
                        // session as active so the data is still usable.
                        if (s.value("members", 1) > 0) active = true;
                        const std::string tool = s.value("tool", std::string("opencode"));
                        auto lanes = s.find("lanes");
                        if (lanes != s.end() && lanes->is_array()) {
                            for (const auto& lane : *lanes) {
                                const double gb = lane.value("gb", 0.0);
                                const std::string phase = lane.value("phase", std::string());
                                if (gb <= 0.0 || phase.empty()) continue;
                                st.usual_by_key[tool + "|" + phase].push_back(gb);
                            }
                        } else {
                            // Backward compatibility with the first history
                            // format (session total, keyed by project).
                            const double gb = s.value("gb", 0.0);
                            if (gb <= 0.0) continue;
                            st.usual_by_key[tool + "|" +
                                            s.value("project", std::string())]
                                .push_back(gb);
                        }
                    }
                }

                // The normal range only uses moments when a watched session
                // was active (Phase 8).
                if (active) st.system_history.emplace_back(t, used);
            } catch (const std::exception&) {
                // A corrupt line does not invalidate the rest of the history.
            }
        }
    }

    while (st.system_history.size() > static_cast<std::size_t>(kHistoryCap))
        st.system_history.pop_front();
    for (auto& [key, values] : st.usual_by_key) {
        (void)key;
        if (values.size() > static_cast<std::size_t>(kHistoryCap))
            values.erase(values.begin(), values.end() - kHistoryCap);
    }

    PW_LOG(LogLevel::Info, "history", "-", "-", "loaded %zu system samples, %zu keys",
           st.system_history.size(), st.usual_by_key.size());
}

void write_history_locked(DaemonState& st, const Snapshot& snap, const MemSample& mem) {
    (void)snap;
    nlohmann::json j;
    j["t"] = static_cast<double>(mem.t_usec) / 1e6;
    j["used_gb"] = static_cast<double>(mem.used) / kGiB;
    j["swap_gb"] = static_cast<double>(mem.swap_used) / kGiB;

    nlohmann::json sessions = nlohmann::json::array();
    for (const auto& s : st.sessions) {
        if (s.state == SessionState::Done) continue;

        std::map<Phase, uint64_t> lanes;
        uint64_t fp = 0;
        for (const auto& m : s.members) {
            fp += m.footprint;
            lanes[m.phase] += m.footprint;
        }

        nlohmann::json o;
        o["id"] = s.id;
        o["tool"] = s.tool;
        o["project"] = s.project;
        o["gb"] = static_cast<double>(fp) / kGiB;
        o["members"] = static_cast<int>(s.members.size());

        nlohmann::json lanes_j = nlohmann::json::array();
        for (const auto& [phase, bytes] : lanes) {
            if (phase == Phase::None || bytes == 0) continue;
            nlohmann::json lane;
            lane["phase"] = phase_name(phase);
            lane["gb"] = static_cast<double>(bytes) / kGiB;
            lanes_j.push_back(std::move(lane));
        }
        o["lanes"] = std::move(lanes_j);
        sessions.push_back(std::move(o));
    }
    j["sessions"] = std::move(sessions);
    const std::string line = j.dump();
    const std::string date = date_of(mem.t_usec);

    append_line(st.history_dir + "/" + date + ".jsonl", line);
    for (const auto& s : st.sessions) {
        if (s.project_path.empty() || s.state == SessionState::Done) continue;
        append_line(s.project_path + "/.procwarden/history/" + date + ".jsonl", line);
    }
}

void* monitor_main(void* arg) {
    auto& st = *static_cast<DaemonState*>(arg);

    while (true) {
        {
            LockGuard guard(st.mu);
            if (st.stop) break;
        }
        sleep_ms(st.cfg.sample_interval_ms);

        auto snap_r = snapshot();
        auto mem_r = mem_sample();
        if (!snap_r.ok() || !mem_r.ok()) {
            PW_LOG(LogLevel::Warn, "monitor", "-", "-", "sample failed");
            continue;
        }
        Snapshot snap = std::move(snap_r.value());
        MemSample mem = mem_r.value();
        mem.processes = static_cast<uint32_t>(snap.procs.size());
        // `procwarden set ram …` overrides the auto-detected capacity so the
        // percentages and the bands are computed against what the user asked
        // for. 0 (the default) keeps hw.memsize.
        if (st.cfg.ram_capacity_gb > 0.0)
            mem.total = static_cast<uint64_t>(st.cfg.ram_capacity_gb * kGiB);

        // libproc lookups are slow on the first sample; do them outside the
        // state lock so the command server never stalls behind them.
        std::unordered_map<int32_t, TagInfo> tags;
        tags.reserve(snap.procs.size());
        for (const auto& p : snap.procs) {
            auto ce = cmdline_env(p.pid, p.start_sec, p.start_usec);
            if (!ce.ok()) continue;
            TagInfo info;
            info.session = ce.value().get("PW_SESSION");
            info.phase = ce.value().get("PW_PHASE");
            info.argv_joined = ce.value().argv_joined();
            tags.emplace(p.pid, std::move(info));
        }

        LockGuard guard(st.mu);
        if (st.stop) break;

        const uint64_t now = snap.t_usec;
        const uint64_t idle_us =
            static_cast<uint64_t>(std::max(st.cfg.idle_seconds, 0)) * 1000000ull;

        st.mem_ring.push_back(mem);
        if (static_cast<int>(st.mem_ring.size()) > kRingPoints)
            st.mem_ring.erase(st.mem_ring.begin());

        std::map<int32_t, double> footprint_gb;

        for (auto& s : st.sessions) {
            if (s.state == SessionState::Done) {
                // Finished sessions keep their last member list only until
                // the processes are really gone; otherwise they would never
                // be pruned and a stale pid could still resolve to them.
                s.members.erase(std::remove_if(s.members.begin(), s.members.end(),
                                               [&](const Member& m) {
                                                   return !identity_alive(
                                                       snap, m.pid, m.start_sec, m.start_usec);
                                               }),
                                s.members.end());
                s.escapees.clear();
                continue;
            }

            auto& rules = st.rules_cache[s.project_path];
            if (rules.rules.empty()) rules = rules_for_project(s.project_path);

            auto lookup = [&](int32_t pid, TagInfo& out) {
                auto it = tags.find(pid);
                if (it == tags.end()) return false;
                out = it->second;
                return true;
            };

            auto res = update_membership(s, snap, rules, st.cfg.idle_seconds, now, lookup);
            s.members = std::move(res.members);
            s.escapees = std::move(res.escapees);
            s.last_seen_usec = now;

            // A lane is done when every member in it has stopped consuming CPU
            // for idle_seconds. Members are re-marked with that mask.
            uint32_t done_mask = 0;
            for (int ph = 1; ph <= 4; ++ph) {
                bool present = false;
                bool all_idle = true;
                uint64_t min_since = now;
                for (const auto& m : s.members) {
                    if (static_cast<int>(m.phase) != ph) continue;
                    present = true;
                    if (m.idle_since_usec == 0)
                        all_idle = false;
                    else
                        min_since = std::min(min_since, m.idle_since_usec);
                }
                if (present && all_idle && now >= min_since && now - min_since >= idle_us)
                    done_mask |= 1u << (ph - 1);
            }
            s.done_phase_mask = done_mask;

            for (auto& m : s.members) {
                const uint32_t bit =
                    m.phase == Phase::None
                        ? 0u
                        : (1u << (static_cast<uint32_t>(m.phase) - 1u));
                m.idle = bit != 0 && (done_mask & bit) != 0 && m.idle_since_usec != 0 &&
                         now >= m.idle_since_usec && now - m.idle_since_usec >= idle_us;
            }

            s.phase_mask = 0;
            uint64_t fp = 0;
            for (const auto& m : s.members) {
                if (m.phase != Phase::None)
                    s.phase_mask |= 1u << (static_cast<uint32_t>(m.phase) - 1u);
                fp += m.footprint;
            }
            footprint_gb[s.id] = static_cast<double>(fp) / kGiB;

            // Owner (launcher) death: apply the detach policy. Before REGISTER
            // the owner start time is unknown, so do not judge liveness yet.
            if (s.owner_pid > 0 && s.owner_start_sec != 0 &&
                !identity_alive(snap, s.owner_pid, s.owner_start_sec, s.owner_start_usec)) {
                if (s.state == SessionState::Active) {
                    s.state = s.on_detach == DetachPolicy::Keep ? SessionState::Detached
                                                                : SessionState::OwnerLost;
                    s.pausable = s.on_detach != DetachPolicy::Keep;
                    PW_LOG(LogLevel::Warn, "monitor", s.project.c_str(), "owner",
                           "launcher %d gone (policy %s)", s.owner_pid, detach_name(s.on_detach));
                    if (s.on_detach == DetachPolicy::Stop) {
                        Job job;
                        job.kind = Job::Kind::Pause;
                        job.sess_id = s.id;
                        enqueue_locked(st, job);
                    } else if (s.on_detach == DetachPolicy::StopAfter10m) {
                        st.detach_deadline[s.id] = now + 600000000ull;
                    }
                }
            }

            auto deadline = st.detach_deadline.find(s.id);
            if (deadline != st.detach_deadline.end() && now >= deadline->second) {
                Job job;
                job.kind = Job::Kind::Pause;
                job.sess_id = s.id;
                enqueue_locked(st, job);
                st.detach_deadline.erase(deadline);
            }
        }

        // Sessions whose owner is gone and whose processes are all gone carry
        // no information; drop them so they do not occupy a slot forever.
        st.sessions.erase(
            std::remove_if(st.sessions.begin(), st.sessions.end(),
                           [](const Session& s) {
                               return s.state != SessionState::Active && s.members.empty();
                           }),
            st.sessions.end());

        // Growth history (1 s samples, last 120 s).
        for (auto& s : st.sessions) {
            if (s.state == SessionState::Done) continue;
            auto& hist = st.session_growth[s.id];
            hist.emplace_back(now, footprint_gb[s.id]);
            if (hist.size() > 120) hist.pop_front();
        }

        const uint64_t history_interval =
            static_cast<uint64_t>(std::max(st.cfg.history_interval_s, 1)) * 1000000ull;
        if (now >= st.last_history_write + history_interval) {
            st.last_history_write = now;

            // The normal range only learns from moments when a watched session
            // was active.
            bool any_active = false;
            for (const auto& s : st.sessions)
                if (!s.members.empty()) any_active = true;
            if (any_active) {
                st.system_history.emplace_back(now, static_cast<double>(mem.used) / kGiB);
                while (st.system_history.size() > static_cast<std::size_t>(kHistoryCap))
                    st.system_history.pop_front();
            }

            // Usual footprint is the median per (tool, phase), with the 90th
            // percentile as the upper limit. A session's usual is the sum of
            // the lanes it currently runs.
            for (auto& s : st.sessions) {
                if (s.state == SessionState::Done) continue;
                std::map<Phase, double> lanes;
                for (const auto& m : s.members)
                    lanes[m.phase] += static_cast<double>(m.footprint) / kGiB;
                for (const auto& [phase, gb] : lanes) {
                    if (phase == Phase::None || gb <= 0.0) continue;
                    auto& values = st.usual_by_key[s.tool + "|" + phase_name(phase)];
                    values.push_back(gb);
                    if (values.size() > static_cast<std::size_t>(kHistoryCap))
                        values.erase(values.begin(), values.end() - kHistoryCap);
                }
            }
            for (auto& s : st.sessions) {
                if (s.state == SessionState::Done) continue;
                double sum = 0.0;
                bool any = false;
                std::map<Phase, uint64_t> lanes;
                for (const auto& m : s.members) lanes[m.phase] += m.footprint;
                for (const auto& [phase, bytes] : lanes) {
                    if (phase == Phase::None || bytes == 0) continue;
                    auto it = st.usual_by_key.find(s.tool + "|" + phase_name(phase));
                    if (it == st.usual_by_key.end() || it->second.size() < 3) continue;
                    sum += percentile(it->second, 50.0);
                    any = true;
                }
                st.usual_gb[s.id] = any ? sum : 0.0;
            }

            write_history_locked(st, snap, mem);

            // Learned normal range for the same weekday/hour bucket when there
            // is enough data, otherwise all history (normal_range falls back
            // to the manual range under 24 h).
            std::vector<double> bucket;
            const uint64_t current_bucket = bucket_of(now);
            for (const auto& [t, v] : st.system_history)
                if (bucket_of(t) == current_bucket) bucket.push_back(v);
            if (bucket.size() <
                static_cast<std::size_t>(st.cfg.baseline_min_hours * 360)) {
                bucket.clear();
                for (const auto& [t, v] : st.system_history) {
                    (void)t;
                    bucket.push_back(v);
                }
            }
            st.normal = normal_range(bucket, st.cfg);
        }

        DecisionInput din;
        din.total = mem.total;
        din.used = mem.used;
        din.pressure_level = mem.pressure_level;
        din.enforce = st.cfg.enforce;
        if (st.mem_ring.size() >= 2) {
            din.swapout_this_sample =
                st.mem_ring.back().swapouts > st.mem_ring[st.mem_ring.size() - 2].swapouts;
        }

        for (const auto& s : st.sessions) {
            if (s.state == SessionState::Done) continue;
            SessionLoad load;
            load.id = s.id;
            load.label = s.tool + ":" + s.project;
            load.footprint_gb = footprint_gb[s.id];
            load.usual_gb = st.usual_gb[s.id];
            load.pausable = s.pausable;
            load.owner_alive =
                s.owner_pid == 0 ||
                identity_alive(snap, s.owner_pid, s.owner_start_sec, s.owner_start_usec);

            bool all_idle = !s.members.empty();
            for (const auto& m : s.members)
                if (!m.idle) all_idle = false;
            load.idle = all_idle;

            const auto& hist = st.session_growth[s.id];
            std::vector<std::pair<uint64_t, double>> points;
            const int take = std::min<int>(30, static_cast<int>(hist.size()));
            for (int i = static_cast<int>(hist.size()) - take; i < static_cast<int>(hist.size());
                 ++i)
                points.push_back(hist[static_cast<std::size_t>(i)]);
            load.growing = growth_stats(points, st.cfg).growing;

            load.above_budget = s.budget_bytes > 0 &&
                                static_cast<uint64_t>(load.footprint_gb * kGiB) > s.budget_bytes;

            const bool ratio_condition =
                load.usual_gb > 0.0 && load.footprint_gb > load.usual_gb * st.cfg.ratio_threshold;
            if (ratio_condition) {
                auto it = st.ratio_since.find(s.id);
                if (it == st.ratio_since.end()) st.ratio_since[s.id] = now;
                load.ratio_high = now >= st.ratio_since[s.id] &&
                                  now - st.ratio_since[s.id] >=
                                      static_cast<uint64_t>(st.cfg.ratio_hold_s) * 1000000ull;
            } else {
                st.ratio_since.erase(s.id);
                load.ratio_high = false;
            }

            din.sessions.push_back(std::move(load));
        }

        const Band band_before = st.decision.band;
        const Decision decision = decide(st.decision, din, st.cfg);
        for (const auto& action : decision.actions) {
            Job job;
            job.kind = action.kind == ActionKind::Terminate ? Job::Kind::Terminate
                                                            : Job::Kind::Pause;
            job.sess_id = action.sess_id;
            st.jobs.push_back(job);
            PW_LOG(LogLevel::Warn, "decision", action.label.c_str(), "enforce",
                   "%s (%s)", action.kind == ActionKind::Terminate ? "terminate" : "pause",
                   action.reason.c_str());
        }
        if (!decision.actions.empty()) st.job_cv.signal();

        // Opt-in desktop notification (`procwarden set notify on`), throttled
        // to one a minute: the band got worse, or the daemon actually acted.
        if (st.cfg.notify && now >= st.last_notify_usec + 60000000ull &&
            (band_rank(decision.band) > band_rank(band_before) ||
             !decision.actions.empty())) {
            st.last_notify_usec = now;
            if (!decision.actions.empty()) {
                const Action& a = decision.actions.front();
                desktop_notify(
                    "ProcWarden",
                    std::string(a.kind == ActionKind::Terminate ? "terminated " : "paused ") +
                        a.label + ": " + a.reason);
            } else {
                char body[192];
                std::snprintf(body, sizeof(body), "%.1f/%.1f GB, band %s - %s",
                              static_cast<double>(mem.used) / kGiB,
                              static_cast<double>(mem.total) / kGiB,
                              band_name(decision.band), decision.reason.c_str());
                desktop_notify("ProcWarden", body);
            }
        }

        if (!st.record_path.empty()) {
            RecordRow row;
            row.t_usec = now;
            row.used = mem.used;
            row.total = mem.total;
            row.swap_used = mem.swap_used;
            row.pressure = mem.pressure_level;
            row.swapout = din.swapout_this_sample;
            row.normal_high_gb = st.normal.high_gb;
            row.band = static_cast<uint8_t>(decision.band);
            row.actions = static_cast<int>(decision.actions.size());
            for (const auto& s : st.sessions) {
                row.escaped += s.escapees.size();
                row.members += s.members.size();
            }
            record_sample(st, row);
        }

        publish_locked(st, snap, mem, decision);
    }
    return nullptr;
}

void record_sample(DaemonState& st, const RecordRow& row) {
    std::ofstream out(st.record_path, std::ios::app);
    if (!out) return;
    char line[320];
    std::snprintf(line, sizeof(line),
                  "%.3f,%.3f,%.3f,%.3f,%.3f,%d,%d,%s,%d,%llu,%llu\n",
                  static_cast<double>(row.t_usec) / 1e6,
                  static_cast<double>(row.used) / kGiB,
                  static_cast<double>(row.total) / kGiB,
                  static_cast<double>(row.swap_used) / kGiB, row.normal_high_gb,
                  row.pressure, row.swapout ? 1 : 0,
                  band_name(static_cast<Band>(row.band)), row.actions,
                  static_cast<unsigned long long>(row.escaped),
                  static_cast<unsigned long long>(row.members));
    out << line;
}

}  // namespace pw
