#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

#include "cli.hpp"
#include "pw/core/snapshot.hpp"
#include "pw/os/pipe.hpp"
#include "pw/os/proc.hpp"
#include "pw/os/signals.hpp"

namespace pw {
namespace {

void sleep_ms(int ms) {
    struct timespec ts {};
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = static_cast<long>(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

bool find_start(int32_t pid, uint64_t& sec, uint64_t& usec) {
    for (int attempt = 0; attempt < 10; ++attempt) {
        auto snap = snapshot();
        if (snap.ok()) {
            for (const auto& p : snap.value().procs) {
                if (p.pid != pid) continue;
                sec = p.start_sec;
                usec = p.start_usec;
                return true;
            }
        }
        sleep_ms(25);
    }
    return false;
}

// "2G" / "512M" / "1024K" -> megabytes (a bare number is megabytes).
long parse_budget_mb(const std::string& s) {
    if (s.empty()) return 0;
    char* end = nullptr;
    const double value = std::strtod(s.c_str(), &end);
    if (value <= 0.0) return 0;
    const char suffix = (end != nullptr && *end != '\0') ? static_cast<char>(*end | 0x20) : 'm';
    switch (suffix) {
        case 'k': return static_cast<long>(value / 1024.0 + 0.5);
        case 'm': return static_cast<long>(value + 0.5);
        case 'g': return static_cast<long>(value * 1024.0 + 0.5);
        case 't': return static_cast<long>(value * 1024.0 * 1024.0 + 0.5);
        default: return static_cast<long>(value + 0.5);
    }
}

// Reads --flag value or --flag=value; returns the value and advances i.
bool take_value(const std::vector<std::string>& args, std::size_t& i, const char* name,
                std::string& out) {
    const std::string flag(name);
    const std::string& arg = args[i];
    if (arg == flag) {
        if (i + 1 >= args.size()) return false;
        out = args[++i];
        return true;
    }
    if (arg.size() > flag.size() && arg.compare(0, flag.size(), flag) == 0 &&
        arg[flag.size()] == '=') {
        out = arg.substr(flag.size() + 1);
        return true;
    }
    return false;
}

uint64_t now_ms() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ull + static_cast<uint64_t>(ts.tv_nsec) / 1000000ull;
}

// Sleeps up to ms, returning early when the queued-interrupt flag is raised.
bool sleep_interruptible(SignalFlag& flag, int ms) {
    const uint64_t deadline = now_ms() + static_cast<uint64_t>(ms);
    while (now_ms() < deadline) {
        if (flag.raised()) return true;
        sleep_ms(50);
    }
    return flag.raised();
}

}  // namespace

int cmd_run(const std::vector<std::string>& args) {
    namespace fs = std::filesystem;

    std::string project = fs::current_path().string();
    std::string phase;
    std::string tool = "opencode";
    std::string session_name;
    std::string detach = "keep";
    std::string wait_str = "600";
    long budget_mb = 0;
    bool pausable = false;
    bool no_daemon = false;
    std::vector<std::string> command;
    bool have_command = false;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        std::string value;
        if (!have_command) {
            if (arg == "--") {
                have_command = true;
                continue;
            }
            if (take_value(args, i, "--project", value)) {
                project = value;
                continue;
            }
            if (take_value(args, i, "--phase", value)) {
                phase = value;
                continue;
            }
            if (take_value(args, i, "--tool", value)) {
                tool = value;
                continue;
            }
            if (take_value(args, i, "--session", value)) {
                session_name = value;
                continue;
            }
            if (take_value(args, i, "--on-detach", value)) {
                detach = value;
                continue;
            }
            if (take_value(args, i, "--wait", value)) {
                wait_str = value;
                continue;
            }
            if (take_value(args, i, "--budget", value)) {
                budget_mb = parse_budget_mb(value);
                continue;
            }
            if (take_value(args, i, "--budget-mb", value)) {
                budget_mb = std::atol(value.c_str());
                continue;
            }
            if (arg == "--pausable") {
                pausable = true;
                continue;
            }
            if (arg == "--no-daemon") {
                no_daemon = true;
                continue;
            }
            if (!arg.empty() && arg[0] == '-') {
                std::fprintf(stderr, "procwarden run: unknown option %s\n", arg.c_str());
                return 2;
            }
            have_command = true;
        }
        command.push_back(arg);
    }
    if (command.empty()) {
        std::fprintf(stderr, "procwarden run: missing command (try: procwarden run -- make test)\n");
        return 2;
    }

    // Detach policies are named after the spec's --on-detach values.
    if (detach == "stop-after=10m" || detach == "stop10m") {
        detach = "stop10m";
    } else if (detach != "stop" && detach != "keep") {
        std::fprintf(stderr,
                     "procwarden run: --on-detach must be stop, keep or stop-after=10m\n");
        return 2;
    }

    SignalFlag sig_int;
    SignalFlag sig_term;
    SignalFlag sig_hup;
    SignalFlag sig_quit;
    sig_int.install(SIGINT);
    sig_term.install(SIGTERM);
    sig_hup.install(SIGHUP);
    sig_quit.install(SIGQUIT);

    auto cfg_r = Config::load(project);
    const Config cfg = cfg_r.ok() ? cfg_r.value() : Config::defaults();
    const int reply_timeout = cfg.ipc_reply_timeout_ms;

    bool have_daemon = false;
    Client client;
    if (!no_daemon) {
        auto client_r = Client::connect(false);
        if (!client_r.ok()) {
            std::fprintf(stderr,
                         "procwarden run: %s\n"
                         "start the daemon first: procwardend --log ~/.procwarden/warden.log &\n"
                         "or install it: procwarden install\n"
                         "or run untracked: procwarden run --no-daemon -- CMD…\n",
                         client_r.error().context.c_str());
            return 75;
        }
        client = std::move(client_r.value());
        have_daemon = true;
    }

    int32_t sess_id = 0;
    bool announced_queue = false;
    if (have_daemon) {
        PwMsg admit = msg_make(OP_ADMIT_REQ, kMtypeNormal, static_cast<int32_t>(getpid()));
        admit.b = tool == "sim" ? 1 : 0;
        admit.a = pausable ? 1 : 0;
        admit.c = static_cast<int64_t>(budget_mb) * 1024 * 1024;
        msg_set_text(admit, project + '\x1f' + session_name + '\x1f' + tool + '\x1f' + phase +
                                '\x1f' + detach);

        const bool forever = (wait_str == "forever");
        const long wait_s = forever ? -1 : std::atol(wait_str.c_str());
        const uint64_t deadline =
            wait_s >= 0 ? now_ms() + static_cast<uint64_t>(wait_s) * 1000ull : UINT64_MAX;

        for (;;) {
            // Lab 5: the handlers only set flags; the loop reacts to them.
            if (sig_int.raised() || sig_term.raised()) {
                PwMsg cancel = msg_make(OP_CANCEL, kMtypeUrgent,
                                        static_cast<int32_t>(getpid()));
                client.request(cancel, 500);
                std::fprintf(stderr, "procwarden: cancelled while queued\n");
                return 130;
            }
            if (now_ms() >= deadline) {
                std::fprintf(stderr, "procwarden run: timed out waiting for a session slot\n");
                return 75;
            }

            auto reply = client.request(admit, reply_timeout);
            if (!reply.ok()) {
                std::fprintf(stderr, "procwarden run: %s\n", reply.error().context.c_str());
                return 75;
            }
            if (reply.value().a == kReplyAdmit) {
                sess_id = reply.value().b;
                break;
            }
            if (reply.value().a == kReplyQueued) {
                if (!announced_queue) {
                    announced_queue = true;
                    std::fprintf(stderr,
                                 "procwarden: queued behind active sessions (position %d)\n",
                                 reply.value().b);
                }
                if (sleep_interruptible(sig_int, 1000)) {
                    PwMsg cancel =
                        msg_make(OP_CANCEL, kMtypeUrgent, static_cast<int32_t>(getpid()));
                    client.request(cancel, 500);
                    std::fprintf(stderr, "procwarden: cancelled while queued\n");
                    return 130;
                }
                continue;
            }
            if (reply.value().a == kReplyTimeout) {
                std::fprintf(stderr, "procwarden run: admission timed out\n");
                return 75;
            }
            std::fprintf(stderr, "procwarden run: refused: %s\n",
                         msg_text(reply.value()).c_str());
            return 75;
        }
    }

    auto errp = Pipe::create();
    if (!errp.ok()) {
        std::fprintf(stderr, "procwarden run: pipe: %s\n", errp.error().context.c_str());
        return 1;
    }

    const pid_t child = fork();
    if (child < 0) {
        std::fprintf(stderr, "procwarden run: fork: %s\n", std::strerror(errno));
        return 1;
    }

    if (child == 0) {
        setpgid(0, 0);
        errp.value().close_read();

        // The launcher owns the tracking; the child gets a clean signal slate.
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);

        if (sess_id != 0) {
            setenv("PW_SESSION", std::to_string(sess_id).c_str(), 1);
            if (!phase.empty()) setenv("PW_PHASE", phase.c_str(), 1);
            else unsetenv("PW_PHASE");
        }

        std::vector<char*> argv;
        argv.reserve(command.size() + 1);
        for (const auto& part : command) argv.push_back(const_cast<char*>(part.c_str()));
        argv.push_back(nullptr);

        execvp(argv[0], argv.data());
        const int err = errno;
        errp.value().write_all(&err, sizeof(err));
        _exit(127);
    }

    errp.value().close_write();
    setpgid(child, child);  // both sides set it; EACCES if already done

    int exec_errno = 0;
    auto read_result = errp.value().read_some(&exec_errno, sizeof(exec_errno));
    if (!read_result.ok() || read_result.value() != 0) {
        std::fprintf(stderr, "procwarden run: cannot exec %s: %s\n", command[0].c_str(),
                     std::strerror(exec_errno != 0 ? exec_errno : EIO));
        int status = 0;
        waitpid(child, &status, 0);
        if (have_daemon && sess_id != 0) {
            PwMsg exited = msg_make(OP_EXITED, kMtypeNormal, static_cast<int32_t>(getpid()));
            exited.sess_id = sess_id;
            client.request(exited, reply_timeout);
        }
        return 127;
    }

    PwMsg reg{};
    if (have_daemon && sess_id != 0) {
        uint64_t child_sec = 0;
        uint64_t child_usec = 0;
        find_start(child, child_sec, child_usec);

        uint64_t owner_sec = 0;
        uint64_t owner_usec = 0;
        find_start(getpid(), owner_sec, owner_usec);

        reg = msg_make(OP_REGISTER, kMtypeNormal, static_cast<int32_t>(getpid()));
        reg.sess_id = sess_id;
        reg.a = static_cast<int32_t>(child);
        reg.root_pid = static_cast<int32_t>(child);
        reg.b = static_cast<int32_t>(child_usec);
        reg.c = static_cast<int64_t>(child_sec);
        msg_set_text(reg, std::to_string(owner_sec) + "," + std::to_string(owner_usec));

        auto registered = client.request(reg, reply_timeout);
        if (!registered.ok() || registered.value().a != kReplyOk) {
            std::fprintf(stderr, "procwarden run: registration failed\n");
            kill(-child, SIGTERM);
            int status = 0;
            waitpid(child, &status, 0);
            return 4;
        }
    }

    bool terminating = false;
    uint64_t terminate_at = 0;
    uint64_t last_heartbeat = 0;
    bool detached_sent = false;
    bool lost_logged = false;

    int status = 0;
    while (true) {
        const pid_t waited = waitpid(child, &status, WNOHANG);
        if (waited == child) break;
        if (waited < 0 && errno != EINTR) break;

        if (sig_int.raised()) {
            sig_int.clear();
            kill(-child, SIGINT);
        }
        if (sig_quit.raised()) {
            sig_quit.clear();
            kill(-child, SIGQUIT);
        }
        if (sig_hup.raised()) {
            sig_hup.clear();
            // Phase 5: a SIGHUP is a detach (terminal closed), not a death.
            // Tell the daemon, let it apply the policy, then keep reaping.
            if (have_daemon && sess_id != 0 && !detached_sent) {
                detached_sent = true;
                PwMsg det = msg_make(OP_DETACHED, kMtypeNormal,
                                     static_cast<int32_t>(getpid()));
                det.sess_id = sess_id;
                msg_set_text(det, detach);
                client.request(det, reply_timeout);
                std::fprintf(stderr, "procwarden: terminal detached (on-detach %s)\n",
                             detach.c_str());
            }
        }
        if (sig_term.raised()) {
            sig_term.clear();
            if (!terminating) {
                terminating = true;
                terminate_at = now_ms();
                kill(-child, SIGTERM);
            }
        }

        const uint64_t t = now_ms();
        if (terminating && t - terminate_at > static_cast<uint64_t>(cfg.grace_ms)) {
            kill(-child, SIGKILL);
            terminating = false;
        }

        if (have_daemon && sess_id != 0 &&
            t - last_heartbeat >= static_cast<uint64_t>(cfg.heartbeat_ms)) {
            last_heartbeat = t;
            PwMsg hb = msg_make(OP_HEARTBEAT, kMtypeNormal, static_cast<int32_t>(getpid()));
            hb.sess_id = sess_id;
            auto hb_reply = client.request(hb, 500);
            // A restarted daemon no longer knows this session: register again.
            if (!hb_reply.ok() || hb_reply.value().a == kReplyRefused) {
                const bool re_registered = reg.op != 0 && client.request(reg, reply_timeout).ok();
                if (re_registered) {
                    if (lost_logged) std::fprintf(stderr, "procwarden: re-registered session %d\n", sess_id);
                    lost_logged = false;
                } else if (!lost_logged) {
                    lost_logged = true;
                    std::fprintf(stderr, "procwarden: daemon lost session %d\n", sess_id);
                }
            } else if (lost_logged) {
                lost_logged = false;
                std::fprintf(stderr, "procwarden: session %d reconnected\n", sess_id);
            }
        }

        sleep_ms(cfg.poll_ms);
    }

    if (have_daemon && sess_id != 0) {
        PwMsg exited = msg_make(OP_EXITED, kMtypeNormal, static_cast<int32_t>(getpid()));
        exited.sess_id = sess_id;
        client.request(exited, reply_timeout);
    }

    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

}  // namespace pw
