#include "doctest.h"

#include <string>
#include <vector>

#include "pw/core/discovery.hpp"

namespace {

using pw::DiscoveryHit;
using pw::ScanProc;
using pw::SessionRule;

std::vector<SessionRule> parse(const std::string& text) {
    auto r = pw::parse_sessions_json(text);
    if (!r.ok()) return {};
    return r.value();
}

const char* kWatchList =
    R"({"version":1,"sessions":[
          {"id":"s-saas","tool":"opencode","project":"my-saas-app",
           "match":{"cwd":"/Users/dev/my-saas-app"}},
          {"id":"s-tools","tool":"sim","project":"tools",
           "match":{"cwd":"/Users/dev/tools","comm":"pw-sim"}}
        ]})";

ScanProc proc_at(int32_t pid, const std::string& cwd, const std::string& comm = "opencode",
                 int32_t uid = 501) {
    ScanProc p;
    p.pid = pid;
    p.ppid = 1;
    p.pgid = pid;
    p.uid = uid;
    p.comm = comm;
    p.cwd = cwd;
    return p;
}

}  // namespace

TEST_CASE("sessions.json parses id, tool, project and match keys") {
    const auto rules = parse(kWatchList);
    REQUIRE(rules.size() == 2);
    CHECK(rules[0].id == "s-saas");
    CHECK(rules[0].tool == "opencode");
    CHECK(rules[0].project == "my-saas-app");
    CHECK(rules[0].cwd == "/Users/dev/my-saas-app");
    CHECK(rules[1].comm == "pw-sim");
}

TEST_CASE("malformed sessions.json is an error, not an empty watch list") {
    CHECK_FALSE(pw::parse_sessions_json("not json at all").ok());
    CHECK_FALSE(pw::parse_sessions_json(R"({"version":2,"sessions":[]})").ok());
    CHECK_FALSE(pw::parse_sessions_json(R"({"version":1,"sessions":{}})").ok());
    CHECK(pw::parse_sessions_json(R"({"version":1,"sessions":[]})").ok());

    // An entry without an id is skipped (it could never be adopted by id).
    const auto no_id = pw::parse_sessions_json(
        R"({"version":1,"sessions":[{"tool":"x","match":{"cwd":"/a"}}]})");
    REQUIRE(no_id.ok());
    CHECK(no_id.value().empty());
}

TEST_CASE("a process in the project directory is a candidate") {
    const auto rules = parse(kWatchList);
    const std::vector<ScanProc> procs{proc_at(4242, "/Users/dev/my-saas-app")};
    const auto hits = pw::discover_candidates(rules, procs, 501);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].session_id == "s-saas");
    CHECK(hits[0].tool == "opencode");
    CHECK(hits[0].project == "my-saas-app");
    CHECK(hits[0].proc.pid == 4242);
}

TEST_CASE("a process outside every rule's directory is never a candidate") {
    const auto rules = parse(kWatchList);
    const std::vector<ScanProc> procs{proc_at(4242, "/Users/dev/other-project"),
                                      proc_at(4243, "/tmp"),
                                      proc_at(4244, "")  // cwd unreadable: no match
    };
    const auto hits = pw::discover_candidates(rules, procs, 501);
    CHECK(hits.empty());
}

TEST_CASE("multiple projects each match only their own directory") {
    const auto rules = parse(kWatchList);
    const std::vector<ScanProc> procs{
        proc_at(100, "/Users/dev/my-saas-app"),
        proc_at(200, "/Users/dev/tools", "pw-sim"),
        proc_at(300, "/Users/dev/my-saas-app", "pw-sim"),
    };
    const auto hits = pw::discover_candidates(rules, procs, 501);
    REQUIRE(hits.size() == 3);
    CHECK(hits[0].session_id == "s-saas");
    CHECK(hits[0].proc.pid == 100);
    CHECK(hits[1].session_id == "s-saas");
    CHECK(hits[1].proc.pid == 300);
    CHECK(hits[2].session_id == "s-tools");
    CHECK(hits[2].proc.pid == 200);

    // The comm key only narrows the rule that carries it: a sleep in the
    // tools directory belongs to neither rule, a sleep in the app directory
    // is still caught by the cwd-only rule.
    const std::vector<ScanProc> same_dir{proc_at(400, "/Users/dev/tools", "sleep"),
                                         proc_at(500, "/Users/dev/my-saas-app", "sleep")};
    const auto second = pw::discover_candidates(rules, same_dir, 501);
    REQUIRE(second.size() == 1);
    CHECK(second[0].session_id == "s-saas");
    CHECK(second[0].proc.pid == 500);
}

TEST_CASE("comm and argv patterns are ANDed with the directory") {
    const auto rules = parse(
        R"({"version":1,"sessions":[
             {"id":"s-argv","tool":"opencode","project":"p",
              "match":{"cwd":"/Users/dev/my-saas-app","comm":"agent",
                      "argv":"agent-42 --phase Plan"}}]})");
    ScanProc p = proc_at(7, "/Users/dev/my-saas-app", "agent");
    p.argv = "agent-42 --phase Plan --extra";
    const auto hits = pw::discover_candidates(rules, {p}, 501);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].session_id == "s-argv");

    p.argv = "agent-42 --phase Build";  // right directory, right comm, wrong argv
    CHECK(pw::discover_candidates(rules, {p}, 501).empty());
    p.argv = "agent-42 --phase Plan";
    p.comm = "other";  // right directory, right argv, wrong comm
    CHECK(pw::discover_candidates(rules, {p}, 501).empty());
}

TEST_CASE("a rule without match keys matches nothing") {
    const auto rules = parse(
        R"({"version":1,"sessions":[{"id":"s-all","tool":"x","project":"p"}]})");
    REQUIRE(rules.size() == 1);
    const std::vector<ScanProc> procs{proc_at(10, "/anything"), proc_at(11, "/other")};
    CHECK(pw::discover_candidates(rules, procs, 501).empty());
}

TEST_CASE("another uid is never a candidate") {
    const auto rules = parse(kWatchList);
    const std::vector<ScanProc> procs{
        proc_at(900, "/Users/dev/my-saas-app", "opencode", 502),  // other uid
        proc_at(901, "/Users/dev/my-saas-app", "opencode", 0),    // root
    };
    CHECK(pw::discover_candidates(rules, procs, 501).empty());
    // The very same rows match once the caller says they are its own uid:
    // the check is "who is asking", not a magic constant in the file.
    const auto hits = pw::discover_candidates(rules, procs, 502);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].proc.pid == 900);
}

TEST_CASE("pid 1 is never a candidate") {
    const auto rules = parse(kWatchList);
    ScanProc init = proc_at(1, "/Users/dev/my-saas-app");
    init.pgid = 1;
    CHECK(pw::discover_candidates(rules, {init}, 501).empty());
}

TEST_CASE("a trailing slash and a malformed pattern do not break matching") {
    const auto rules = parse(
        R"({"version":1,"sessions":[
             {"id":"s-slash","tool":"t","project":"p","match":{"cwd":"/Users/dev/app/"}},
             {"id":"s-bad","tool":"t","project":"p","match":{"cwd":"/Users/dev/app","comm":"[("}}
        ]})");
    const std::vector<ScanProc> procs{proc_at(50, "/Users/dev/app")};
    const auto hits = pw::discover_candidates(rules, procs, 501);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].session_id == "s-slash");  // the broken regex never matches
}

TEST_CASE("rules_need_cwd / rules_need_argv tell the sampler what to read") {
    const auto keyed = parse(kWatchList);
    CHECK(pw::rules_need_cwd(keyed));
    CHECK_FALSE(pw::rules_need_argv(keyed));

    const auto argv_only = parse(
        R"({"version":1,"sessions":[{"id":"s","tool":"t","project":"p",
                                      "match":{"argv":"foo"}}]})");
    CHECK_FALSE(pw::rules_need_cwd(argv_only));
    CHECK(pw::rules_need_argv(argv_only));

    const auto no_rules = std::vector<SessionRule>{};
    CHECK_FALSE(pw::rules_need_cwd(no_rules));
    CHECK_FALSE(pw::rules_need_argv(no_rules));
}

TEST_CASE("find_session_rule resolves the sessions.json id") {
    const auto rules = parse(kWatchList);
    const pw::SessionRule* hit = pw::find_session_rule(rules, "s-tools");
    REQUIRE(hit != nullptr);
    CHECK(hit->project == "tools");
    CHECK(pw::find_session_rule(rules, "s-nope") == nullptr);
}
