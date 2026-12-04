#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pw/result.hpp"

namespace pw {

// Phase 6 - session discovery (the watch list), the read-only half of
// adoption. Contract: brief section 3.1.
//
//   .procwarden/sessions.json =
//     {"version":1,
//      "sessions":[{"id":"s-...","tool":"opencode",
//                   "project":"my-saas-app","match":{...}}]}
//
// Supported `match` keys (every key that is set must hold - they are ANDed):
//   cwd   exact project working directory of the candidate. Trailing slashes
//         are ignored; "~" is not expanded (use an absolute path). The
//         caller resolves symlinks in the *rule's* path before matching,
//         because the kernel hands out resolved paths (DEV-009).
//   comm  ECMAScript regex searched in the process name (ProcInfo.comm).
//   argv  ECMAScript regex searched in the joined argv (cmdline_env).
//
// A rule whose match object is empty matches *nothing*: a watch-list entry
// has to say what to watch, so a stray entry can never sweep up the process
// table. Discovery only *lists* candidates - registration is always an
// explicit `procwarden ctl adopt`, never silent (brief Phase 6).
struct SessionRule {
    std::string id;      // "s-..." from sessions.json (stored as Session.name)
    std::string tool;
    std::string project;
    std::string cwd;
    std::string comm;
    std::string argv;
};

// One process as the matcher sees it. Pure data: the caller (the sampler)
// fills cwd/argv only for the processes a rule actually asks about, because
// those two fields cost a syscall each.
struct ScanProc {
    int32_t pid = 0;
    int32_t ppid = 0;
    int32_t pgid = 0;
    int32_t uid = 0;
    uint64_t start_sec = 0;
    uint64_t start_usec = 0;
    std::string comm;
    std::string cwd;   // cwd_of(pid), empty unless a rule has match.cwd
    std::string argv;  // cmdline_env(pid).argv_joined(), ditto match.argv
};

struct DiscoveryHit {
    std::string session_id;  // sessions.json id of the matching rule
    std::string tool;
    std::string project;
    ScanProc proc;
};

// Pure: parse the contents of sessions.json. Malformed JSON, a wrong version
// or a non-array "sessions" is an Error; a single malformed entry is skipped.
Result<std::vector<SessionRule>> parse_sessions_json(const std::string& text);

// Pure: sampler hints - does any rule need cwd_of() / cmdline_env() read?
// Keeping these out of the per-process loop is the difference between one
// syscall per process and none (the monitor's lesson: slow syscalls stay
// out of the hot path).
bool rules_need_cwd(const std::vector<SessionRule>& rules);
bool rules_need_argv(const std::vector<SessionRule>& rules);

// Pure: the decision function. No system calls - it matches strings that are
// already in the ScanProc rows. Never matches: another uid, pid <= 1, or a
// rule without match keys. One hit per (rule, process) pair, in rule order.
std::vector<DiscoveryHit> discover_candidates(const std::vector<SessionRule>& rules,
                                               const std::vector<ScanProc>& procs,
                                               int32_t own_uid);

// Pure: look a rule up by its sessions.json id (nullptr when absent).
const SessionRule* find_session_rule(const std::vector<SessionRule>& rules,
                                      const std::string& id);

}  // namespace pw
