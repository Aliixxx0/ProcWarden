#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "cli.hpp"
#include "pw/os/proc.hpp"

namespace pw {

int cmd_ctl(const std::vector<std::string>& args) {
    if (args.empty()) {
        std::fprintf(stderr,
                     "usage: procwarden ctl <kill|pause|resume|renice|budget|adopt|discover> "
                     "<session|pid|pid:N> [--confirm]\n");
        return 2;
    }

    const std::string op = args[0];
    if (op == "discover")  // `ctl discover` == `procwarden discover`
        return cmd_discover(std::vector<std::string>(args.begin() + 1, args.end()));

    bool confirm = false;
    int nice_value = 10;
    long budget_mb = 0;
    std::string tool = "opencode";
    std::string project;
    std::string path;
    std::string pgid;
    std::string target;
    std::string id;      // sessions.json id for `ctl adopt --id s-…`
    std::string pid_arg; // candidate pid for `ctl adopt --pid N`

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--confirm") {
            confirm = true;
        } else if (arg == "--nice" && i + 1 < args.size()) {
            nice_value = std::atoi(args[++i].c_str());
        } else if (arg == "--mb" && i + 1 < args.size()) {
            budget_mb = std::atol(args[++i].c_str());
        } else if (arg == "--tool" && i + 1 < args.size()) {
            tool = args[++i];
        } else if (arg == "--project" && i + 1 < args.size()) {
            project = args[++i];
        } else if (arg == "--path" && i + 1 < args.size()) {
            path = args[++i];
        } else if (arg == "--pgid" && i + 1 < args.size()) {
            pgid = args[++i];
        } else if (arg == "--id" && i + 1 < args.size()) {
            id = args[++i];
        } else if (arg == "--pid" && i + 1 < args.size()) {
            pid_arg = args[++i];
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "procwarden ctl: unknown option %s\n", arg.c_str());
            return 2;
        } else {
            target = arg;
        }
    }

    if (op != "adopt" && (!id.empty() || !pid_arg.empty())) {
        std::fprintf(stderr, "procwarden ctl: --id and --pid are adopt options\n");
        return 2;
    }

    // Validation happens before any daemon contact: `ctl adopt --id` decides
    // read-only (sessions.json + a fresh snapshot), so a refusal needs no
    // running daemon.
    PwMsg msg = msg_make(0, kMtypeNormal, 0);

    if (op == "adopt") {
        std::string name;  // sessions.json id, reused as Session.name
        if (!id.empty()) {
            // Consent round trip for a discovered session: the labels come
            // from the file, and the pid must actually match the rule it is
            // adopted under - discovery is read-only, adoption re-checks it.
            if (path.empty()) path = ".";
            auto rules_result = load_watch_rules(path);
            if (!rules_result.ok()) {
                std::fprintf(stderr, "procwarden ctl adopt: %s\n",
                             rules_result.error().context.c_str());
                return 2;
            }
            const SessionRule* rule = find_session_rule(rules_result.value(), id);
            if (rule == nullptr) {
                std::fprintf(stderr,
                             "procwarden ctl adopt: no session '%s' in %s/.procwarden/"
                             "sessions.json (see `procwarden discover`)\n",
                             id.c_str(), path.c_str());
                return 2;
            }
            if (pid_arg.empty()) {
                std::fprintf(stderr,
                             "procwarden ctl adopt: --id needs the candidate pid from "
                             "`procwarden discover` (--pid N)\n");
                return 2;
            }
            const int32_t pid = static_cast<int32_t>(std::atoi(pid_arg.c_str()));
            if (pid <= 1) {
                std::fprintf(stderr, "procwarden ctl adopt: bad pid '%s'\n", pid_arg.c_str());
                return 2;
            }
            auto snap = snapshot();
            if (!snap.ok()) {
                std::fprintf(stderr, "procwarden ctl adopt: %s\n",
                             snap.error().context.c_str());
                return 1;
            }
            const ProcInfo* found = find_proc(snap.value(), pid);
            if (found == nullptr) {
                std::fprintf(stderr,
                             "procwarden ctl adopt: pid %d is not a running process of "
                             "this user\n",
                             pid);
                return 1;
            }
            const std::vector<SessionRule> one{*rule};
            const ScanProc sp = scan_proc_of(*found, rules_need_cwd(one),
                                             rules_need_argv(one));
            const std::vector<DiscoveryHit> hits =
                discover_candidates(one, {sp}, static_cast<int32_t>(getuid()));
            if (hits.empty()) {
                std::fprintf(stderr,
                             "procwarden ctl adopt: pid %d does not match rule '%s' "
                             "in sessions.json; refusing (no silent adoption)\n",
                             pid, id.c_str());
                return 1;
            }
            tool = rule->tool;
            project = rule->project;
            if (!rule->cwd.empty()) path = rule->cwd;
            if (project.empty()) {
                // Fallback label: the last path component, like the daemon's
                // base_name() for hand-made adopt requests.
                std::string base = path;
                while (base.size() > 1 && base.back() == '/') base.pop_back();
                const auto slash = base.find_last_of('/');
                project = slash == std::string::npos ? base : base.substr(slash + 1);
            }
            pgid = std::to_string(sp.pgid);
            name = id;
        } else if (pgid.empty()) {
            std::fprintf(stderr, "procwarden ctl adopt: --pgid is required\n");
            return 2;
        }
        if (path.empty()) path = ".";
        if (project.empty()) project = path;
        msg = msg_make(OP_ADOPT, kMtypeNormal, 0);
        std::string text = tool + "|" + project + "|" + path + "|" + pgid;
        if (!name.empty()) text += "|" + name;
        msg_set_text(msg, text);
    } else {
        if (target.empty()) {
            std::fprintf(stderr, "procwarden ctl: session id or pid required\n");
            return 2;
        }
        // <session>, <pid> or pid:<pid>. The daemon resolves a bare number
        // as a session id first, then as a member pid.
        std::string number = target;
        if (number.rfind("pid:", 0) == 0) number = number.substr(4);
        bool digits = !number.empty();
        for (char c : number)
            if (c < '0' || c > '9') digits = false;
        if (!digits) {
            std::fprintf(stderr, "procwarden ctl: bad session/pid '%s'\n", target.c_str());
            return 2;
        }
        const int32_t sess = static_cast<int32_t>(std::atoi(number.c_str()));
        if (sess <= 0) {
            std::fprintf(stderr, "procwarden ctl: bad session/pid '%s'\n", target.c_str());
            return 2;
        }

        if (op == "kill") {
            if (!confirm) {
                std::fprintf(stderr,
                             "procwarden ctl kill: refusing without --confirm "
                             "(this terminates a session)\n");
                return 2;
            }
            msg = msg_make(OP_KILL, kMtypeNormal, 0);
        } else if (op == "pause") {
            msg = msg_make(OP_PAUSE, kMtypeNormal, 0);
        } else if (op == "resume") {
            msg = msg_make(OP_RESUME, kMtypeNormal, 0);
        } else if (op == "renice") {
            msg = msg_make(OP_RENICE, kMtypeNormal, 0);
            msg.a = nice_value;
        } else if (op == "budget") {
            if (budget_mb <= 0) {
                std::fprintf(stderr, "procwarden ctl budget: --mb N is required\n");
                return 2;
            }
            msg = msg_make(OP_SET_BUDGET, kMtypeNormal, 0);
            msg.c = static_cast<int64_t>(budget_mb) * 1024 * 1024;
        } else {
            std::fprintf(stderr, "procwarden ctl: unknown operation '%s'\n", op.c_str());
            return 2;
        }
        msg.sess_id = sess;
        msg.root_pid = sess;  // pid hint when the id is a process, not a session
    }

    auto client = Client::connect(false);
    if (!client.ok()) {
        std::fprintf(stderr, "procwarden ctl: %s\n", client.error().context.c_str());
        return 3;
    }
    auto reply = client.value().request(msg, 2000);
    if (!reply.ok()) {
        std::fprintf(stderr, "procwarden ctl: %s\n", reply.error().context.c_str());
        return 1;
    }
    const int32_t code = reply.value().a;
    if (code == kReplyOk || code == kReplyAdmit) {
        // kReplyAdmit carries the new session id in `b` (adopt); everything
        // else answers with kReplyOk and a text.
        if (code == kReplyAdmit)
            std::printf("ok: %s session %d\n", msg_text(reply.value()).c_str(),
                        reply.value().b);
        else
            std::printf("ok: %s\n", msg_text(reply.value()).c_str());
        return 0;
    }
    std::fprintf(stderr, "procwarden ctl: %s\n", msg_text(reply.value()).c_str());
    return 1;
}

}  // namespace pw
