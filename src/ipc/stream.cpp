#include "pw/ipc/stream.hpp"

#include <cstdio>

#include <nlohmann/json.hpp>

namespace pw {
namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
constexpr double kMiB = 1024.0 * 1024.0;  // swap is reported in MiB in the stream

const char* item_status_name(ItemStatus s) {
    switch (s) {
        case ItemStatus::Ready: return "ready";
        case ItemStatus::Clearing: return "clearing";
        case ItemStatus::Freed: return "freed";
        case ItemStatus::Failed: return "failed";
    }
    return "ready";
}

const char* agent_status_name(uint8_t s) {
    switch (s) {
        case 1: return "idle";
        case 2: return "done";
        default: return "active";
    }
}

}  // namespace

std::string status_to_json(const StatusTable& t, bool include_procs) {
    using nlohmann::json;
    // §3.4 schema: one JSON object per line for the IDE. The extra fields
    // (ids, members, owner) are what `ctl` and `cleanup` need to be driven
    // from that same stream.
    nlohmann::json j;
    j["schema"] = 1;  // bumped only when a field an IDE reader uses is removed
    j["sample_no"] = t.header.sample_no;
    j["t"] = static_cast<double>(t.header.t_usec) / 1e6;
    j["t_usec"] = t.header.t_usec;
    j["band"] = band_name(static_cast<Band>(t.sys.band));
    j["enforce"] = t.sys.enforce != 0;
    j["pressure"] = pressure_name(t.sys.pressure_level);
    j["total"] = t.sys.total;
    j["used"] = t.sys.used;
    j["swap_used"] = t.sys.swap_used;
    j["swap_total"] = t.sys.swap_total;
    j["processes"] = t.sys.processes;

    // The documented §3.4 shapes (used by the IDE contract and the tests).
    json ram;
    ram["used_gb"] = static_cast<double>(t.sys.used) / kGiB;
    ram["total_gb"] = static_cast<double>(t.sys.total) / kGiB;
    ram["cached_gb"] = static_cast<double>(t.sys.cache) / kGiB;
    ram["free_gb"] = static_cast<double>(t.sys.phys_free) / kGiB;
    j["ram"] = std::move(ram);
    j["cache_gb"] = static_cast<double>(t.sys.cache) / kGiB;
    json swap;
    swap["used_mb"] = static_cast<double>(t.sys.swap_used) / kMiB;
    j["swap"] = std::move(swap);
    j["normal"] = {{"low_gb", t.normal.low_gb},
                   {"high_gb", t.normal.high_gb},
                   {"mode", t.normal.mode == 0 ? "auto" : "manual"}};

    json sessions = json::array();
    for (int i = 0; i < kMaxSessions; ++i) {
        const StatusSession& s = t.sessions[i];
        if (s.id == 0) continue;
        json o;
        o["id"] = s.id;
        o["tool"] = std::string(s.tool, strnlen(s.tool, sizeof(s.tool)));
        o["project"] = std::string(s.project, strnlen(s.project, sizeof(s.project)));
        o["name"] = std::string(s.name, strnlen(s.name, sizeof(s.name)));
        o["budget_gb"] = static_cast<double>(s.budget_bytes) / kGiB;
        o["state"] = session_state_name(static_cast<SessionState>(s.state));
        o["members"] = s.members;
        o["gb"] = static_cast<double>(s.footprint) / kGiB;
        o["footprint"] = s.footprint;
        o["rss_upper"] = s.rss_upper;
        o["usual_gb"] = s.usual_gb;
        o["ratio"] = s.ratio;
        o["owner_alive"] = s.owner_alive != 0;
        sessions.push_back(std::move(o));
    }
    j["sessions"] = std::move(sessions);

    json agents = json::array();
    for (int i = 0; i < kMaxAgents; ++i) {
        const StatusAgent& a = t.agents[i];
        if (a.sess_id == 0) continue;
        json o;
        o["sess_id"] = a.sess_id;
        o["phase"] = phase_name(static_cast<Phase>(a.phase));
        o["status"] = agent_status_name(a.status);
        o["gb"] = static_cast<double>(a.footprint) / kGiB;
        o["idle_gb"] = static_cast<double>(a.idle_bytes) / kGiB;
        o["footprint"] = a.footprint;
        o["idle_bytes"] = a.idle_bytes;
        agents.push_back(std::move(o));
    }
    j["agents"] = std::move(agents);

    // Process rows from §3.3, including the escaped flag the membership
    // engine sets for setsid/fork escapees. `--no-procs` keeps the key but
    // skips the rows (up to 512 of them are ~100 KB of every line); the
    // `escaped` count is still computed, so it stays true.
    json procs = json::array();
    int escaped = 0;
    for (int i = 0; i < kMaxProcs; ++i) {
        const StatusProc& p = t.procs[i];
        if (p.pid == 0) continue;
        if (p.escaped != 0) ++escaped;
        if (!include_procs) continue;
        json o;
        o["pid"] = p.pid;
        o["ppid"] = p.ppid;
        o["pgid"] = p.pgid;
        o["sess_id"] = p.sess_id;
        o["phase"] = phase_name(static_cast<Phase>(p.phase));
        o["state"] = static_cast<int>(p.state);
        o["footprint"] = p.footprint;
        o["rss"] = p.rss;
        o["escaped"] = p.escaped != 0;
        procs.push_back(std::move(o));
    }
    j["procs"] = std::move(procs);
    j["escaped"] = escaped;

    char hash[24];
    std::snprintf(hash, sizeof(hash), "%016llx",
                  static_cast<unsigned long long>(t.cleanup.plan_hash));

    json cleanup;
    cleanup["hash"] = hash;
    cleanup["state"] = static_cast<int>(t.cleanup.state);
    cleanup["count"] = t.cleanup.count;
    cleanup["ram_gb"] = 0.0;
    cleanup["disk_gb"] = 0.0;
    json items = json::array();
    for (int i = 0; i < t.cleanup.count && i < kMaxCleanupItems; ++i) {
        const StatusCleanupItem& it = t.cleanup.items[i];
        json o;
        o["label"] = std::string(it.label, strnlen(it.label, sizeof(it.label)));
        o["bytes"] = it.bytes;
        o["kind"] = it.kind == static_cast<uint8_t>(ItemKind::Disk) ? "disk" : "ram";
        o["status"] = item_status_name(static_cast<ItemStatus>(it.status));
        items.push_back(std::move(o));
        if (it.kind == static_cast<uint8_t>(ItemKind::Disk))
            cleanup["disk_gb"] = cleanup["disk_gb"].get<double>() +
                                 static_cast<double>(it.bytes) / kGiB;
        else
            cleanup["ram_gb"] = cleanup["ram_gb"].get<double>() +
                                static_cast<double>(it.bytes) / kGiB;
    }
    cleanup["items"] = std::move(items);
    j["cleanup"] = std::move(cleanup);

    json chart = json::array();
    for (int i = 0; i < kRingPoints; ++i) {
        const StatusRing& r = t.ring[i];
        if (r.t_usec == 0) continue;
        json point = json::array();
        point.push_back(static_cast<double>(r.t_usec) / 1e6);
        point.push_back(static_cast<double>(r.ram) / kGiB);
        point.push_back(static_cast<double>(r.swap) / kGiB);
        chart.push_back(std::move(point));
    }
    j["chart"] = std::move(chart);

    return j.dump();
}

}  // namespace pw
