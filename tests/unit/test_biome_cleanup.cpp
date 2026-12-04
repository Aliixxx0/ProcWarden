#include "doctest.h"

#include <string>
#include <vector>

#include "pw/core/cleanup.hpp"

namespace {

pw::StrayProc stray(int32_t pid, const std::string& exe, std::vector<std::string> argv,
                    const std::string& cwd, uint64_t footprint) {
    pw::StrayProc s;
    s.pid = pid;
    s.start_sec = 11;
    s.start_usec = 22;
    s.footprint = footprint;
    s.exe = exe;
    s.argv = std::move(argv);
    s.cwd = cwd;
    return s;
}

const pw::CleanupItem* find_stray_item(const pw::CleanupPlan& plan) {
    for (const auto& item : plan.items)
        if (item.label == "stray Biome server/LSP processes") return &item;
    return nullptr;
}

int items_holding_pid(const pw::CleanupPlan& plan, int32_t pid) {
    int count = 0;
    for (const auto& item : plan.items)
        for (const auto& ref : item.pids)
            if (ref.pid == pid) {
                ++count;
                break;
            }
    return count;
}

pw::Session done_session_with(int32_t pid) {
    pw::Session s;
    s.id = 7;
    s.project = "demo";
    s.state = pw::SessionState::Done;
    pw::Member m;
    m.pid = pid;
    m.start_sec = 11;
    m.start_usec = 22;
    m.phase = pw::Phase::Test;
    m.footprint = 1ull << 20;
    m.idle = true;
    s.members.push_back(m);
    return s;
}

}  // namespace

TEST_CASE("stray biome detection accepts server and LSP argv markers") {
    const bool server = pw::is_stray_biome_process(
        "/opt/homebrew/bin/biome",
        {"/opt/homebrew/bin/biome", "__run_server", "--stop-on-disconnect",
         "--log-path=/Users/u/Library/Caches/dev.biomejs.biome"});
    CHECK(server);

    const bool lsp = pw::is_stray_biome_process(
        "/opt/homebrew/Cellar/biome/2.1.1/bin/biome",
        {"/opt/homebrew/bin/biome", "lsp-proxy", "--stdio"});
    CHECK(lsp);

    // Basename only (no path): still decided by the argv marker.
    const bool bare = pw::is_stray_biome_process("biome", {"biome", "__run_server"});
    CHECK(bare);
}

TEST_CASE("stray biome detection rejects Apple daemons and plain runs") {
    // Apple's Biome-framework daemons: same-ish name, never ours (invariant 7).
    const bool tricket = pw::is_stray_biome_process(
        "/usr/libexec/biometrickitd", {"/usr/libexec/biometrickitd", "__run_server"});
    CHECK_FALSE(tricket);

    const bool biomed = pw::is_stray_biome_process(
        "/System/Library/PrivateFrameworks/BiomeStreams.framework/Support/biomed",
        {"/System/Library/PrivateFrameworks/BiomeStreams.framework/Support/biomed",
         "lsp-proxy", "--stdio"});
    CHECK_FALSE(biomed);

    // /usr/local is rejected wholesale: system trees are off limits.
    const bool local = pw::is_stray_biome_process(
        "/usr/local/bin/biome", {"/usr/local/bin/biome", "__run_server"});
    CHECK_FALSE(local);

    // A plain lint run is not a stray server.
    const bool check = pw::is_stray_biome_process(
        "/opt/homebrew/bin/biome", {"/opt/homebrew/bin/biome", "check", "."});
    CHECK_FALSE(check);

    const bool no_argv = pw::is_stray_biome_process("/opt/homebrew/bin/biome", {});
    CHECK_FALSE(no_argv);

    const bool no_exe = pw::is_stray_biome_process("", {"__run_server"});
    CHECK_FALSE(no_exe);

    // argv[0] is the program-name slot, not an argument.
    const bool slot = pw::is_stray_biome_process("/opt/homebrew/bin/biome", {"__run_server"});
    CHECK_FALSE(slot);
}

TEST_CASE("planner proposes stray biome processes as one RAM item") {
    pw::CleanupInput in;
    in.include = {"biome"};
    in.include_ram = true;
    in.include_disk = false;
    in.strays.push_back(
        stray(101, "/opt/homebrew/bin/biome",
              {"/opt/homebrew/bin/biome", "__run_server"}, "/Users/u/proj", 300ull << 20));
    in.strays.push_back(stray(102, "/opt/homebrew/bin/biome",
                              {"/opt/homebrew/bin/biome", "check", "."}, "", 100));
    in.strays.push_back(stray(103, "/usr/libexec/biometrickitd",
                              {"/usr/libexec/biometrickitd", "__run_server"}, "", 100));
    in.strays.push_back(
        stray(104, "/opt/homebrew/bin/biome",
              {"/opt/homebrew/bin/biome", "lsp-proxy", "--stdio"}, "/Users/u/proj2",
              100ull << 20));

    const auto plan = pw::plan_cleanup(in);
    const pw::CleanupItem* item = find_stray_item(plan);
    REQUIRE(item != nullptr);

    CHECK(item->kind == pw::ItemKind::Ram);
    REQUIRE(item->pids.size() == 2);
    CHECK(item->pids[0].pid == 101);
    CHECK(item->pids[1].pid == 104);
    // Identity travels with the row: the executor re-checks it per kill().
    CHECK(item->pids[0].start_sec == 11);
    CHECK(item->pids[0].start_usec == 22);
    // The item states the summed footprint of the processes it would stop.
    CHECK(item->bytes == (300ull << 20) + (100ull << 20));
    CHECK(plan.ram_bytes == item->bytes);
    CHECK(plan.disk_bytes == 0);

    const bool pids_in_detail =
        item->detail.find("pids 101,104") != std::string::npos;
    CHECK(pids_in_detail);
    const bool cwd_a = item->detail.find("/Users/u/proj") != std::string::npos;
    const bool cwd_b = item->detail.find("/Users/u/proj2") != std::string::npos;
    CHECK(cwd_a);
    CHECK(cwd_b);
}

TEST_CASE("stray item follows cleanup.include") {
    pw::CleanupInput in;
    in.include = {"npm"};
    in.include_ram = true;
    in.include_disk = false;
    in.strays.push_back(
        stray(101, "/opt/homebrew/bin/biome",
              {"/opt/homebrew/bin/biome", "__run_server"}, "/Users/u/proj", 1 << 20));

    const auto plan = pw::plan_cleanup(in);
    const bool absent = find_stray_item(plan) == nullptr;
    CHECK(absent);
    CHECK(plan.items.empty());
}

TEST_CASE("a pid claimed by a session is never double-planned as stray") {
    pw::CleanupInput in;
    in.include = {"biome", "sims"};
    in.sessions.push_back(done_session_with(101));
    in.strays.push_back(
        stray(101, "/opt/homebrew/bin/biome",
              {"/opt/homebrew/bin/biome", "__run_server"}, "/Users/u/proj", 1 << 20));

    const auto plan = pw::plan_cleanup(in);
    // Registered work wins the claim; the stray row adds no second item.
    CHECK(items_holding_pid(plan, 101) == 1);
    const bool stray_absent = find_stray_item(plan) == nullptr;
    CHECK(stray_absent);
}

TEST_CASE("a running session's member is never planned as a stray") {
    pw::CleanupInput in;
    in.include = {"biome", "idle_agents"};
    pw::Session s;
    s.id = 1;
    s.project = "app";
    s.state = pw::SessionState::Active;
    pw::Member m;
    m.pid = 101;
    m.start_sec = 11;
    m.start_usec = 22;
    m.phase = pw::Phase::Build;
    m.footprint = 1ull << 20;
    m.idle = false;  // running work: no other item claims it either
    s.members.push_back(m);
    in.sessions.push_back(s);
    in.strays.push_back(
        stray(101, "/opt/homebrew/bin/biome",
              {"/opt/homebrew/bin/biome", "__run_server"}, "/Users/u/proj", 1 << 20));

    const auto plan = pw::plan_cleanup(in);
    CHECK(items_holding_pid(plan, 101) == 0);
    const bool stray_absent = find_stray_item(plan) == nullptr;
    CHECK(stray_absent);
}
