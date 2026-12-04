#include "pw/core/discovery.hpp"

#include <cerrno>
#include <map>
#include <regex>

#include <nlohmann/json.hpp>

namespace pw {
namespace {

// Path equality for match.cwd: "/a/b" == "/a/b/", and "/" stays "/".
std::string norm_dir(std::string s) {
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

// Cached so one discovery pass compiles each pattern at most once. A
// malformed pattern compiles to nullptr and simply matches nothing, which is
// what a hand-edited sessions.json deserves.
const std::regex* compiled(const std::string& pattern) {
    static std::map<std::string, std::regex> cache;
    auto it = cache.find(pattern);
    if (it != cache.end()) return &it->second;
    try {
        auto inserted = cache.emplace(pattern, std::regex(pattern, std::regex::ECMAScript));
        return &inserted.first->second;
    } catch (const std::regex_error&) {
        return nullptr;
    }
}

}  // namespace

Result<std::vector<SessionRule>> parse_sessions_json(const std::string& text) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const nlohmann::json::exception& e) {
        return Result<std::vector<SessionRule>>::err(
            EINVAL, std::string("sessions.json: not JSON (") + e.what() + ")");
    }
    if (!j.is_object())
        return Result<std::vector<SessionRule>>::err(EINVAL,
                                                     "sessions.json: not a JSON object");
    if (j.contains("version") && j["version"] != 1)
        return Result<std::vector<SessionRule>>::err(EINVAL,
                                                     "sessions.json: unsupported version");
    if (j.contains("sessions") && !j["sessions"].is_array())
        return Result<std::vector<SessionRule>>::err(EINVAL,
                                                     "sessions.json: \"sessions\" is not an array");

    std::vector<SessionRule> out;
    if (!j.contains("sessions")) return out;

    for (const auto& entry : j["sessions"]) {
        if (!entry.is_object()) continue;
        try {
            SessionRule r;
            r.id = entry.value("id", std::string());
            if (r.id.empty()) continue;  // an entry without an id is not adoptable
            r.tool = entry.value("tool", std::string("opencode"));
            if (r.tool.empty()) r.tool = "opencode";
            r.project = entry.value("project", std::string());
            if (entry.contains("match") && entry["match"].is_object()) {
                const auto& m = entry["match"];
                r.cwd = m.value("cwd", std::string());
                r.comm = m.value("comm", std::string());
                r.argv = m.value("argv", std::string());
            }
            out.push_back(std::move(r));
        } catch (const nlohmann::json::exception&) {
            // One hand-edited entry with a wrong type must not hide the rest.
        }
    }
    return out;
}

bool rules_need_cwd(const std::vector<SessionRule>& rules) {
    for (const auto& r : rules)
        if (!r.cwd.empty()) return true;
    return false;
}

bool rules_need_argv(const std::vector<SessionRule>& rules) {
    for (const auto& r : rules)
        if (!r.argv.empty()) return true;
    return false;
}

const SessionRule* find_session_rule(const std::vector<SessionRule>& rules,
                                      const std::string& id) {
    for (const auto& r : rules)
        if (r.id == id) return &r;
    return nullptr;
}

std::vector<DiscoveryHit> discover_candidates(const std::vector<SessionRule>& rules,
                                               const std::vector<ScanProc>& procs,
                                               int32_t own_uid) {
    std::vector<DiscoveryHit> hits;
    for (const auto& rule : rules) {
        // Safety invariant 7 (brief 1.2): another uid, PID 1, and a rule that
        // says nothing to watch are never candidates, no matter what the
        // file asks for.
        const bool keyed = !rule.cwd.empty() || !rule.comm.empty() || !rule.argv.empty();
        if (!keyed) continue;
        for (const auto& p : procs) {
            if (p.uid != own_uid || p.pid <= 1) continue;
            if (!rule.cwd.empty() && norm_dir(p.cwd) != norm_dir(rule.cwd)) continue;
            if (!rule.comm.empty()) {
                const std::regex* re = compiled(rule.comm);
                if (re == nullptr || !std::regex_search(p.comm, *re)) continue;
            }
            if (!rule.argv.empty()) {
                const std::regex* re = compiled(rule.argv);
                if (re == nullptr || !std::regex_search(p.argv, *re)) continue;
            }
            DiscoveryHit hit;
            hit.session_id = rule.id;
            hit.tool = rule.tool;
            hit.project = rule.project;
            hit.proc = p;
            hits.push_back(std::move(hit));
        }
    }
    return hits;
}

}  // namespace pw
