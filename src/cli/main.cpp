#include <unistd.h>

#include <cstdio>
#include <string>
#include <vector>

#include "cli.hpp"
#include "theme.hpp"
#include "pw/os/signals.hpp"

#ifndef PW_VERSION
#define PW_VERSION "unknown"
#endif

namespace {

// Global look flags, accepted by every command:
//   --color=always|never|auto   force colours on/off, or follow the terminal
//   --color / --no-color        short forms
// NO_COLOR in the environment does the same thing as --no-color.
void apply_color_flags(std::vector<std::string>& args) {
    std::vector<std::string> keep;
    keep.reserve(args.size());
    for (const std::string& a : args) {
        if (a == "--no-color") {
            pw::theme::g_mode = pw::theme::Mode::Never;
            continue;
        }
        if (a == "--color") {
            pw::theme::g_mode = pw::theme::Mode::Always;
            continue;
        }
        if (a.rfind("--color=", 0) == 0) {
            const std::string v = a.substr(8);
            if (v == "always" || v == "yes" || v == "on")
                pw::theme::g_mode = pw::theme::Mode::Always;
            else if (v == "never" || v == "no" || v == "off")
                pw::theme::g_mode = pw::theme::Mode::Never;
            else
                pw::theme::g_mode = pw::theme::Mode::Auto;
            continue;
        }
        keep.push_back(a);
    }
    args.swap(keep);
}

void usage() {
    std::printf(
        "ProcWarden - memory warden for coding agents\n"
        "\n"
        "usage: procwarden <command> [options]\n"
        "\n"
        "  run [options] -- <command>   run a command inside a tracked session\n"
        "      --project DIR            project root (default: cwd)\n"
        "      --session NAME           label for the session\n"
        "      --phase Plan|Build|Test|Review\n"
        "      --tool NAME              tool tag (default: opencode)\n"
        "      --budget 2G              soft memory budget (K/M/G/T suffix)\n"
        "      --on-detach stop|keep|stop-after=10m\n"
        "      --pausable               allow pausing this session\n"
        "      --wait N|forever         queue timeout in seconds (default 600)\n"
        "      --no-daemon              run untracked when the daemon is down\n"
        "\n"
        "  init [--storage local|shared] [--force]\n"
        "                                create .procwarden/ in this project\n"
        "  install [--no-start] [--no-init] [--skip-graphify]\n"
        "                                LaunchAgent + editor panel + init\n"
        "  uninstall [--purge]          reverse install\n"
        "\n"
        "  settings [--json]            show every setting and what it does\n"        "  set ram <size|auto>          capacity for percentages/bands (e.g. 16G, auto)\n"
        "  set agents <1-64>            how many sessions run at the same time\n"
        "  set errors <quiet|normal|verbose>   how much gets logged\n"
        "  set policy <observe|enforce> observe = it only logs what it would do (default)\n"
        "  doctor [--json]            check graphify, daemon, config, history, disk\n"
        "  history [--days N] [--json] what the baselines learned, with a chart\n"
        "\n"
        "  colours: --color=always|never|auto  (or set NO_COLOR in the environment)\n"
        "  --version | -V                print the ProcWarden version\n"
        "\n"
        "  watch [--json] [--no-procs] [--interval MS]  live dashboard from the daemon\n"
        "                                --json --no-procs = lean lines, no process rows\n"
        "  status [--json]                  one-line status (works without daemon)\n"
        "  discover [--project DIR]         list sessions.json candidates (read-only)\n"
        "  setup [--mode every|specific] [--agents a,b,c] [--write]\n"
        "                                first-run: every session vs specific agents\n"
        "  top                              ncurses process view\n"
        "\n"
        "  ctl kill <session|pid> --confirm   terminate a session\n"
        "  ctl pause|resume <session|pid>     SIGSTOP / SIGCONT\n"
        "  ctl renice <session|pid> --nice N\n"
        "  ctl budget <session|pid> --mb N   set a soft budget\n"
        "  ctl adopt --id s-… --pid N [--path DIR]\n"
        "                                adopt a session listed by discover\n"
        "  ctl adopt --tool T --project P --path DIR --pgid N\n"
        "                                adopt by hand (consent-only path)\n"
        "  ctl discover [--project DIR]  list sessions.json candidates (read-only)\n"
        "\n"
        "  cleanup plan [--ram-only|--disk-only]\n"
        "  cleanup apply <plan-hash>\n");
}

}  // namespace

int main(int argc, char** argv) {
    pw::SignalFlag::ignore(SIGPIPE);

    std::vector<std::string> args(argv + 1, argv + argc);
    apply_color_flags(args);
    if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
        usage();
        return args.empty() ? 2 : 0;
    }
    if (args.size() == 1 && (args[0] == "--version" || args[0] == "-V" || args[0] == "version")) {
        std::printf("ProcWarden %s\n", PW_VERSION);
        return 0;
    }

    const std::string command = args[0];
    const std::vector<std::string> rest(args.begin() + 1, args.end());

    if (command == "run") return pw::cmd_run(rest);
    if (command == "init") return pw::cmd_init(rest);
    if (command == "settings" || command == "config") return pw::cmd_settings(rest);
    if (command == "set") return pw::cmd_set(rest);
    if (command == "doctor") return pw::cmd_doctor(rest);
    if (command == "history") return pw::cmd_history(rest);
    if (command == "watch") return pw::cmd_watch(rest);
    if (command == "discover") return pw::cmd_discover(rest);
    if (command == "status") return pw::cmd_status(rest);
    if (command == "ctl") return pw::cmd_ctl(rest);
    if (command == "cleanup") return pw::cmd_cleanup(rest);
    if (command == "top") return pw::cmd_top(rest);
    if (command == "install") return pw::cmd_install(rest, argv[0]);
    if (command == "uninstall") return pw::cmd_uninstall(rest, argv[0]);
    if (command == "setup") return pw::cmd_setup(rest);

    std::fprintf(stderr, "procwarden: unknown command '%s'\n", command.c_str());
    usage();
    return 2;
}
