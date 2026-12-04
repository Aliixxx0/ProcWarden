#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "cli.hpp"
#include "pw/core/discovery.hpp"
#include "pw/os/proc.hpp"

namespace pw {
namespace {

// argv may legitimately contain newlines (a `python3 -c` script); the listing
// stays one line per field so it can be grepped and parsed.
std::string one_line(std::string s) {
    for (char& c : s)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    return s;
}

}  // namespace

// Reads <project>/.procwarden/sessions.json (brief 3.1) into rules.
// Shared by `discover` and `ctl adopt --id`, so both read the same file and
// both go through the same pure parser.
Result<std::vector<SessionRule>> load_watch_rules(const std::string& project_dir) {
    const std::string path =
        (std::filesystem::path(project_dir) / ".procwarden" / "sessions.json").string();
    std::ifstream in(path);
    if (!in)
        return Result<std::vector<SessionRule>>::err(
            ENOENT, "no watch list at " + path + " (run `procwarden init` first)");
    std::stringstream buf;
    buf << in.rdbuf();

    auto parsed = parse_sessions_json(buf.str());
    if (!parsed.ok())
        return Result<std::vector<SessionRule>>::err(parsed.error().code,
                                                      path + ": " + parsed.error().context);
    // The kernel reports a resolved cwd (macOS /var is a symlink to
    // /private/var), so resolve the rule's path the same way before it is
    // compared. The matcher itself stays syscall-free: string equality over
    // what the caller hands it (DEV-009).
    for (auto& rule : parsed.value()) {
        if (rule.cwd.empty()) continue;
        std::error_code ec;
        const auto resolved =
            std::filesystem::weakly_canonical(std::filesystem::path(rule.cwd), ec);
        if (!ec) rule.cwd = resolved.string();
    }
    return parsed;
}

// ProcInfo -> matcher row. uid comes from the process itself: snapshot()
// enumerates PROC_UID_ONLY, but the row carries it so the pure matcher can
// enforce "never another uid" regardless of who built the list.
ScanProc scan_proc_of(const ProcInfo& p, bool need_cwd, bool need_argv) {
    ScanProc sp;
    sp.pid = p.pid;
    sp.ppid = p.ppid;
    sp.pgid = p.pgid;
    sp.uid = static_cast<int32_t>(getuid());
    sp.start_sec = p.start_sec;
    sp.start_usec = p.start_usec;
    sp.comm = p.comm;
    if (need_cwd) {
        auto cwd = cwd_of(p.pid);
        if (cwd.ok()) sp.cwd = cwd.value();
    }
    if (need_argv) {
        auto env = cmdline_env(p.pid, p.start_sec, p.start_usec);
        if (env.ok()) sp.argv = env.value().argv_joined();
    }
    return sp;
}

// `procwarden discover` - read-only listing of the sessions.json watch list.
// It never contacts the daemon and never registers anything: adoption is the
// separate, explicit `procwarden ctl adopt --id … --pid …` round trip.
int cmd_discover(const std::vector<std::string>& args) {
    namespace fs = std::filesystem;
    std::string project = fs::current_path().string();

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--project" && i + 1 < args.size()) {
            project = args[++i];
        } else {
            std::fprintf(stderr,
                         "usage: procwarden discover [--project DIR]\n");
            return 2;
        }
    }

    auto rules_result = load_watch_rules(project);
    if (!rules_result.ok()) {
        std::fprintf(stderr, "procwarden discover: %s\n",
                     rules_result.error().context.c_str());
        return 1;
    }
    const std::vector<SessionRule>& rules = rules_result.value();
    if (rules.empty()) {
        std::printf("# %s/.procwarden/sessions.json has no adoptable entries\n"
                    "# add {\"id\":\"s-…\",\"tool\":\"…\",\"project\":\"…\","
                    "\"match\":{\"cwd\":\"%s\"}}\n",
                    project.c_str(), project.c_str());
        return 0;
    }

    const bool need_cwd = rules_need_cwd(rules);
    const bool need_argv = rules_need_argv(rules);

    auto snap = snapshot();
    if (!snap.ok()) {
        std::fprintf(stderr, "procwarden discover: %s\n", snap.error().context.c_str());
        return 1;
    }

    // Never list ourselves or the caller (a shell / IDE sits in the project
    // directory by construction, but it is not a session candidate).
    const pid_t self = getpid();
    const pid_t parent = getppid();
    std::vector<ScanProc> procs;
    procs.reserve(snap.value().procs.size());
    for (const auto& p : snap.value().procs) {
        if (p.pid <= 1 || p.pid == self || p.pid == parent) continue;
        procs.push_back(scan_proc_of(p, need_cwd, need_argv));
    }

    const std::vector<DiscoveryHit> hits =
        discover_candidates(rules, procs, static_cast<int32_t>(getuid()));

    std::printf("# watch list %s/.procwarden/sessions.json: %zu rule(s), %zu candidate(s)\n"
                "# read-only: nothing is adopted until you run `procwarden ctl adopt`\n",
                project.c_str(), rules.size(), hits.size());
    for (const auto& hit : hits) {
        std::printf("candidate session=%s tool=%s project=%s pid=%d pgid=%d cwd=%s\n",
                    one_line(hit.session_id).c_str(), one_line(hit.tool).c_str(),
                    one_line(hit.project).c_str(), hit.proc.pid, hit.proc.pgid,
                    one_line(hit.proc.cwd).c_str());
        std::printf("  comm=%s\n", one_line(hit.proc.comm).c_str());
        if (!hit.proc.argv.empty())
            std::printf("  argv=%s\n", one_line(hit.proc.argv).c_str());
    }
    if (hits.empty()) {
        std::printf("no candidates\n");
    } else {
        std::printf("# adopt one with:\n"
                    "#   procwarden ctl adopt --id %s --pid %d --path %s\n",
                    hits.front().session_id.c_str(), hits.front().proc.pid,
                    project.c_str());
    }
    return 0;
}

}  // namespace pw
