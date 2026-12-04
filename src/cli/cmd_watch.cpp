#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "cli.hpp"
#include "pw/os/mem.hpp"
#include "pw/os/proc.hpp"
#include "pw/os/signals.hpp"

namespace pw {

int cmd_watch(const std::vector<std::string>& args) {
    bool json = false;
    bool once = false;
    bool include_procs = true;  // `--no-procs`: drop the ~100 KB of process rows
    int interval = 500;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--json") {
            json = true;
        } else if (args[i] == "--once") {
            once = true;  // one line (or one frame) and exit - for scripts
        } else if (args[i] == "--no-procs") {
            include_procs = false;
        } else if (args[i] == "--interval" && i + 1 < args.size()) {
            interval = std::atoi(args[++i].c_str());
            if (interval < 100) interval = 100;
        } else {
            std::fprintf(stderr,
                         "procwarden watch: unknown option %s\n"
                         "usage: procwarden watch [--json] [--no-procs] [--once] [--interval MS]\n",
                         args[i].c_str());
            return 2;
        }
    }
    if (!include_procs && !json) {
        // The dashboard never printed process rows, so there is nothing to
        // save - say so instead of silently ignoring the flag.
        std::fprintf(stderr,
                     "procwarden watch: --no-procs only makes sense with --json\n"
                     "  the dashboard does not print process rows; drop --no-procs or add --json\n");
        return 2;
    }

    auto client = Client::connect(true);
    if (!client.ok()) {
        std::fprintf(stderr, "procwarden watch: %s\n", client.error().context.c_str());
        return 3;
    }

    SignalFlag sig_int;
    SignalFlag sig_term;
    sig_int.install(SIGINT);
    sig_term.install(SIGTERM);

    StatusTable copy {};
    uint32_t last_sample = 0;
    int stale_ticks = 0;
    while (!sig_int.raised() && !sig_term.raised()) {
        if (!client.value().refresh(copy)) {
            cli_sleep_ms(interval);
            continue;
        }
        // The daemon recreates the segment on restart; detect a frozen
        // sample counter and re-attach instead of streaming stale data.
        if (copy.header.sample_no == last_sample) {
            if (++stale_ticks >= 4) {
                client.value().reopen();
                stale_ticks = 0;
            }
        } else {
            last_sample = copy.header.sample_no;
            stale_ticks = 0;
        }
        if (json) {
            // The IDE reads this through a pipe: exit cleanly on EPIPE.
            const std::string line = status_to_json(copy, include_procs) + "\n";
            if (std::fwrite(line.data(), 1, line.size(), stdout) != line.size() ||
                std::fflush(stdout) != 0)
                break;
        } else {
            draw_dashboard(copy);
            // `procwarden watch | head -8`: the reader is gone, so every write
            // now fails. Leave instead of spinning on a broken pipe.
            if (ferror(stdout)) break;
        }
        if (once) break;  // one sample is what --once promised
        cli_sleep_ms(interval);
    }
    if (!json) std::printf("\n");
    return 0;
}

int cmd_status(const std::vector<std::string>& args) {
    bool json = false;
    for (const auto& arg : args) {
        if (arg == "--json")
            json = true;
        else {
            std::fprintf(stderr, "procwarden status: unknown option %s\n", arg.c_str());
            return 2;
        }
    }

    auto client = Client::connect(true);
    if (client.ok()) {
        StatusTable copy {};
        // The daemon publishes on its first sample (~1 s). Wait for real
        // numbers instead of printing an empty table.
        for (int i = 0; i < 6; ++i) {
            if (client.value().refresh(copy) && copy.sys.total > 0) break;
            cli_sleep_ms(250);
        }
        if (client.value().refresh(copy)) {
            if (copy.sys.total == 0) {
                std::fprintf(stderr,
                             "procwarden status: the daemon has not published a sample yet\n");
                return 1;
            }
            if (json)
                std::printf("%s\n", status_to_json(copy).c_str());
            else
                print_status_line(copy);
            return 0;
        }
    }

    auto mem = mem_sample();
    auto snap = snapshot();
    if (!mem.ok()) {
        std::fprintf(stderr, "procwarden status: %s\n", mem.error().context.c_str());
        return 1;
    }
    const MemSample& m = mem.value();
    if (json) {
        std::printf(
            "{\"daemon\":false,\"total\":%llu,\"used\":%llu,\"swap_used\":%llu,"
            "\"processes\":%zu,\"pressure\":\"%s\"}\n",
            static_cast<unsigned long long>(m.total), static_cast<unsigned long long>(m.used),
            static_cast<unsigned long long>(m.swap_used),
            snap.ok() ? snap.value().procs.size() : 0, pressure_name(m.pressure_level));
    } else {
        std::printf("daemon: not running\n");
        std::printf("used=%s/%s swap=%s procs=%zu pressure=%s\n", fmt_bytes(m.used).c_str(),
                    fmt_bytes(m.total).c_str(), fmt_bytes(m.swap_used).c_str(),
                    snap.ok() ? snap.value().procs.size() : 0,
                    pressure_name(m.pressure_level));
    }
    return 0;
}

}  // namespace pw
