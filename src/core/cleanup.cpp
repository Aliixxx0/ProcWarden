#include "pw/core/cleanup.hpp"

#include <algorithm>
#include <cstdio>
#include <unordered_set>

#include "pw/core/sha256.hpp"

namespace pw {
namespace {

bool enabled(const std::vector<std::string>& include, const char* key) {
    return std::find(include.begin(), include.end(), key) != include.end();
}

bool cache_enabled(const std::vector<std::string>& include, const std::string& label) {
    for (const auto& key : include) {
        if (key == "sims" || key == "idle_agents" || key == "leftover_servers") continue;
        if (label == key) return true;
    }
    return false;
}

std::string phase_label(Phase p) {
    switch (p) {
        case Phase::Plan: return "Plan";
        case Phase::Build: return "Build";
        case Phase::Test: return "Test";
        case Phase::Review: return "Review";
        case Phase::None: break;
    }
    return "None";
}

std::string gb_string(uint64_t bytes) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f GB",
                  static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    return buf;
}

std::string basename_of(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

bool is_stray_biome_process(const std::string& exe, const std::vector<std::string>& argv) {
    if (exe.empty()) return false;
    // Apple's system paths first: /usr/libexec/biometrickitd and the
    // BiomeStreams biomed are never ours to signal (invariant 7), whatever
    // their argv looks like.
    if (exe.starts_with("/System/") || exe.starts_with("/usr/")) return false;
    // Exact basename: rejects biometrickitd, biomed, biomejs-anything.
    if (basename_of(exe) != "biome") return false;
    // argv[0] is the program-name slot; the marker must be a real argument,
    // so a plain `biome check .` is not a stray server.
    for (std::size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "__run_server" || argv[i] == "lsp-proxy") return true;
    }
    return false;
}

CleanupPlan plan_cleanup(const CleanupInput& in) {
    CleanupPlan plan;
    std::unordered_set<int32_t> claimed;

    auto claim = [&](int32_t pid) { return claimed.insert(pid).second; };

    if (in.include_ram) {
        // Leftover dev servers: registered sessions in OWNER_LOST (or detached
        // past their policy) that still listen. Unmanaged listeners are never
        // candidates.
        if (enabled(in.include, "leftover_servers")) {
            for (const auto& port : in.ports) {
                if (!port.leftover || port.pid <= 1) continue;
                if (!claim(port.pid)) continue;

                ProcRef ref{port.pid, 0, 0};
                uint64_t bytes = port.bytes;
                for (const auto& s : in.sessions) {
                    if (s.id != port.sess_id) continue;
                    for (const auto& m : s.members) {
                        if (m.pid != port.pid) continue;
                        ref.start_sec = m.start_sec;
                        ref.start_usec = m.start_usec;
                        if (bytes == 0) bytes = m.footprint;
                    }
                }
                if (ref.start_sec == 0) continue;  // no verified identity

                CleanupItem item;
                item.kind = ItemKind::Ram;
                item.label = "leftover server :" + std::to_string(port.port);
                item.detail = port.project.empty() ? "listening process" : port.project;
                item.bytes = bytes;
                item.pids.push_back(ref);
                plan.items.push_back(std::move(item));
            }
        }

        // App simulations: Test-phase pw-sim members whose run has finished
        // (idle >= idle_seconds) but which are still resident.
        {
            CleanupItem sims;
            sims.kind = ItemKind::Ram;
            int count = 0;
            for (const auto& s : in.sessions) {
                if (s.state == SessionState::Done || s.state == SessionState::OwnerLost)
                    continue;
                for (const auto& m : s.members) {
                    if (!m.is_sim || m.phase != Phase::Test || !m.idle) continue;
                    if (!claim(m.pid)) continue;
                    sims.pids.push_back(ProcRef{m.pid, m.start_sec, m.start_usec});
                    sims.bytes += m.footprint;
                    ++count;
                }
            }
            if (count > 0) {
                sims.label = std::to_string(count) +
                             (count == 1 ? " app simulation" : " app simulations");
                sims.detail = "finished but still resident";
                plan.items.push_back(std::move(sims));
            }
        }

        // Whole sessions whose launcher is gone or which already finished:
        // everything that is not already a more specific item.
        for (const auto& s : in.sessions) {
            if (s.state != SessionState::Done && s.state != SessionState::OwnerLost) continue;
            CleanupItem item;
            item.kind = ItemKind::Ram;
            item.label = "session " + s.project + " (" + session_state_name(s.state) + ")";
            item.sess_id = s.id;
            for (const auto& m : s.members) {
                if (!claim(m.pid)) continue;
                item.pids.push_back(ProcRef{m.pid, m.start_sec, m.start_usec});
                item.bytes += m.footprint;
            }
            if (item.pids.empty()) continue;
            item.detail = "terminate " + std::to_string(item.pids.size()) + " processes";
            item.whole_session = true;
            plan.items.push_back(std::move(item));
        }

        // Idle agent workers: members idle in a phase lane that is done.
        // Active phase leaders are never included.
        for (const auto& s : in.sessions) {
            if (s.state == SessionState::Done || s.state == SessionState::OwnerLost) continue;
            for (Phase phase : {Phase::Plan, Phase::Build, Phase::Test, Phase::Review}) {
                const uint32_t bit = 1u << (static_cast<uint32_t>(phase) - 1u);
                if ((s.done_phase_mask & bit) == 0) continue;

                CleanupItem item;
                item.kind = ItemKind::Ram;
                item.sess_id = s.id;
                for (const auto& m : s.members) {
                    if (m.phase != phase || !m.idle) continue;
                    // The leader of an active phase is never idle work, but a
                    // simulation that already finished may have been claimed
                    // by the app-simulation item above.
                    if (m.leader) continue;
                    if (!claim(m.pid)) continue;
                    item.pids.push_back(ProcRef{m.pid, m.start_sec, m.start_usec});
                    item.bytes += m.footprint;
                }
                if (item.pids.empty()) continue;
                item.label = "idle " + phase_label(phase) + " lane in " + s.project;
                item.detail = "terminate " + std::to_string(item.pids.size()) + " processes";
                plan.items.push_back(std::move(item));
            }
        }

        // Stray Biome linter processes (server / LSP proxy). They are
        // unmanaged, so they are only ever *proposed* here: nothing is
        // signalled until the plan is approved (invariant 5), and the
        // executor re-checks (pid, start) identity per process (invariant 2).
        // Registered work claims its pids first (items above), so a session
        // member is never double-listed.
        if (enabled(in.include, "biome")) {
            // Members of sessions that are still running are in use: never
            // cleanup victims (invariant 1, brief "Never" row - the frontmost
            // editor's processes stay). Eligible members of Done/OwnerLost
            // sessions were already claimed by the items above.
            std::unordered_set<int32_t> in_use;
            for (const auto& s : in.sessions) {
                if (s.state == SessionState::Done || s.state == SessionState::OwnerLost)
                    continue;
                for (const auto& m : s.members) in_use.insert(m.pid);
            }
            CleanupItem item;
            item.kind = ItemKind::Ram;
            std::string pid_list;
            std::string cwd_list;
            for (const auto& stray : in.strays) {
                if (!is_stray_biome_process(stray.exe, stray.argv)) continue;
                if (in_use.count(stray.pid) != 0) continue;
                if (!claim(stray.pid)) continue;
                item.pids.push_back(ProcRef{stray.pid, stray.start_sec, stray.start_usec});
                item.bytes += stray.footprint;
                if (!pid_list.empty()) pid_list += ',';
                pid_list += std::to_string(stray.pid);
                if (!stray.cwd.empty() && cwd_list.find(stray.cwd) == std::string::npos) {
                    if (!cwd_list.empty()) cwd_list += ' ';
                    cwd_list += stray.cwd;
                }
            }
            if (!item.pids.empty()) {
                item.label = "stray Biome server/LSP processes";
                // The item states the summed footprint (item.bytes, shown by
                // the plan) plus the pid list and cwd it would stop.
                item.detail = "pids " + pid_list + " cwd " + (cwd_list.empty() ? "?" : cwd_list);
                plan.items.push_back(std::move(item));
            }
        }
    }

    if (in.include_disk) {
        for (const auto& cache : in.caches) {
            if (cache.bytes == 0) continue;
            if (!cache_enabled(in.include, cache.label)) continue;
            CleanupItem item;
            item.kind = ItemKind::Disk;
            item.label = cache.label + " cache";
            item.detail = cache.path;
            item.bytes = cache.bytes;
            item.command = cache.command;
            plan.items.push_back(std::move(item));
        }
    }

    std::sort(plan.items.begin(), plan.items.end(), [](const CleanupItem& a, const CleanupItem& b) {
        if (a.kind != b.kind) return static_cast<int>(a.kind) < static_cast<int>(b.kind);
        if (a.label != b.label) return a.label < b.label;
        return a.detail < b.detail;
    });

    for (const auto& item : plan.items) {
        if (item.kind == ItemKind::Ram)
            plan.ram_bytes += item.bytes;
        else
            plan.disk_bytes += item.bytes;
    }
    plan.hash = plan_hash(plan.items);
    return plan;
}

namespace {

std::string canonical_items(const std::vector<CleanupItem>& items, bool with_bytes) {
    std::string canon;
    for (const auto& item : items) {
        canon += std::to_string(static_cast<int>(item.kind));
        canon += '|';
        canon += item.label;
        canon += '|';
        canon += item.detail;
        canon += '|';
        if (with_bytes) {
            canon += std::to_string(item.bytes);
            canon += '|';
        }
        canon += std::to_string(item.sess_id);
        canon += '|';
        for (const auto& ref : item.pids) {
            canon += std::to_string(ref.pid);
            canon += ':';
            canon += std::to_string(ref.start_sec);
            canon += ':';
            canon += std::to_string(ref.start_usec);
            canon += ',';
        }
        canon += '|';
        canon += item.command;
        canon += '\n';
    }
    return canon;
}

uint64_t digest_prefix(const std::string& canon) {
    const auto digest = sha256(canon.data(), canon.size());
    uint64_t h = 0;
    for (int i = 0; i < 8; ++i) h = (h << 8) | digest[static_cast<std::size_t>(i)];
    return h;
}

}  // namespace

uint64_t plan_hash(const std::vector<CleanupItem>& items) {
    return digest_prefix(canonical_items(items, true));
}

uint64_t item_identity_hash(const std::vector<CleanupItem>& items) {
    return digest_prefix(canonical_items(items, false));
}

std::string plan_summary(const CleanupPlan& p) {
    return "RAM " + gb_string(p.ram_bytes) + ", disk " + gb_string(p.disk_bytes) + ", " +
           std::to_string(p.items.size()) + " items, hash " + [&] {
               char buf[24];
               std::snprintf(buf, sizeof(buf), "%016llx",
                             static_cast<unsigned long long>(p.hash));
               return std::string(buf);
           }();
}

void fill_status_cleanup(StatusCleanup& out, const CleanupPlan& plan) {
    out = StatusCleanup{};
    out.plan_hash = plan.hash;
    out.state = static_cast<uint8_t>(CleanupState::Ready);
    int n = 0;
    for (const auto& item : plan.items) {
        if (n >= kMaxCleanupItems) break;
        StatusCleanupItem& dst = out.items[n];
        dst.kind = static_cast<uint8_t>(item.kind);
        dst.status = static_cast<uint8_t>(ItemStatus::Ready);
        dst.bytes = item.bytes;
        status_set_str(dst.label, sizeof(dst.label), item.label);
        status_set_str(dst.detail, sizeof(dst.detail), item.detail);
        ++n;
    }
    out.count = static_cast<uint8_t>(n);
}

}  // namespace pw
