#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "cli.hpp"
#include "theme.hpp"
#include "pw/os/mem.hpp"

// `procwarden settings` - show what is configured and what each thing does.
// `procwarden set <key> <value>` - change exactly one thing, say so, reload the
// daemon. Everything lives in ~/.procwarden/config.json, which the daemon reads
// (a project's .procwarden/settings.json overrides it for that project only).

namespace pw {
namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
constexpr const char* kConfigPath = "/config.json";

std::string home_config_path() { return procwarden_home() + kConfigPath; }

nlohmann::json read_home_config() {
    std::ifstream in(home_config_path());
    if (!in) return nlohmann::json::object();
    try {
        nlohmann::json j;
        in >> j;
        return j.is_object() ? j : nlohmann::json::object();
    } catch (const std::exception&) {
        return nlohmann::json::object();
    }
}

bool write_home_config(const nlohmann::json& j) {
    std::error_code ec;
    std::filesystem::create_directories(procwarden_home(), ec);
    const std::string path = home_config_path();
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << j.dump(2) << "\n";
        if (!out.good()) return false;
    }
    chmod(tmp.c_str(), 0600);
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

// Ask a running daemon to re-read its configuration.
void reload_daemon(std::string& note) {
    auto client = Client::connect(false);
    if (!client.ok()) {
        note = "daemon not running - the change applies the next time it starts";
        return;
    }
    PwMsg msg = msg_make(OP_SETTINGS_RELOAD, kMtypeNormal, 0);
    auto reply = client.value().request(msg, 2000);
    if (reply.ok() && reply.value().a == kReplyOk)
        note = "daemon reloaded the settings";
    else if (reply.ok())
        note = "daemon refused the reload: " + msg_text(reply.value());
    else
        note = "could not reach the daemon: " + reply.error().context;
}

// "16G" / "8192M" / "auto" / "0" -> GB (0 means auto-detect).
bool parse_ram_gb(const std::string& in, double& out_gb) {
    std::string s = in;
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == "auto" || s == "detect" || s == "0" || s == "0g") {
        out_gb = 0.0;
        return true;
    }
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == nullptr || end == s.c_str() || v <= 0.0) return false;
    const std::string unit = end;
    if (unit.empty() || unit == "g" || unit == "gb")
        out_gb = v;
    else if (unit == "m" || unit == "mb")
        out_gb = v / 1024.0;
    else if (unit == "t" || unit == "tb")
        out_gb = v * 1024.0;
    else if (unit == "k" || unit == "kb")
        out_gb = v / (1024.0 * 1024.0);
    else
        return false;
    return true;
}

bool parse_int(const std::string& in, long& out) {
    if (in.empty()) return false;
    char* end = nullptr;
    const long v = std::strtol(in.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') return false;
    out = v;
    return true;
}

bool parse_bool_word(const std::string& in, const char* a, const char* b, bool& out) {
    std::string s = in;
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == a) {
        out = true;
        return true;
    }
    if (s == b) {
        out = false;
        return true;
    }
    return false;
}

void print_set_usage() {
    std::printf(
        "%sProcWarden - change one setting%s\n"
        "\n"
        "  %sprocwarden set ram <size|auto>%s      capacity for percentages and bands\n"
        "                               e.g. 16G, 8192M, auto (auto = read hw.memsize)\n"
        "  %sprocwarden set agents <1-64>%s        how many sessions run at once\n"
        "  %sprocwarden set errors <level>%s       quiet | normal | verbose\n"
        "  %sprocwarden set policy <mode>%s        observe (default, only logs) | enforce\n"
        "  %sprocwarden set alerts <level>%s       quiet | balanced | proactive\n"
        "  %sprocwarden set range <low>-<high>%s   normal range in GB, or auto (e.g. 5-9)\n"
        "  %sprocwarden set idle <seconds>%s       when a quiet lane counts as idle (1-3600)\n"
        "  %sprocwarden set cleanup always-ask%s   cleanup can never run unattended\n"
        "  %sprocwarden set notify <on|off>%s        desktop notification when it matters\n"
        "  %sprocwarden set sample <ms>%s           how often the daemon samples (200-60000)\n"
        "  %sprocwarden set growth <MB/s>%s         what counts as a growing session (0.1-1000)\n"
        "  %sprocwarden set grace <seconds>%s       SIGTERM before SIGKILL (1-3600)\n"
        "  %sprocwarden set budget-cap <percent>%s  the most of RAM a budget may claim\n"
        "  %sprocwarden set band-worse <1-100>%s    samples a band must stay worse before it drops\n"
        "  %sprocwarden set band-better <1-100>%s   samples before a band recovers (plus the margin)\n"
        "  %sprocwarden set ratio <1.0-10.0>%s      how many times usual before the panel says so\n"
        "  %sprocwarden set ratio-hold <1-600>%s    seconds the ratio must stay high before it counts\n"
        "  %sprocwarden set swapout <hits>/<window>%s  swap-out samples needed (each 1-20, e.g. 5/10)\n"
        "  %sprocwarden set baseline-days <1-365>%s how far back the normal range looks\n"
        "\n"
        "  %sprocwarden settings%s                 show everything with explanations\n"
        "  %sprocwarden doctor%s                   check it all and say how to fix it\n",
        theme::head(), theme::reset(),   // title
        theme::value(), theme::reset(),  // ram
        theme::value(), theme::reset(),  // agents
        theme::value(), theme::reset(),  // errors
        theme::value(), theme::reset(),  // policy
        theme::value(), theme::reset(),  // alerts
        theme::value(), theme::reset(),  // range
        theme::value(), theme::reset(),  // idle
        theme::value(), theme::reset(),  // cleanup
        theme::value(), theme::reset(),  // notify
        theme::value(), theme::reset(),  // sample
        theme::value(), theme::reset(),  // growth
        theme::value(), theme::reset(),  // grace
        theme::value(), theme::reset(),  // budget-cap
        theme::value(), theme::reset(),  // band-worse
        theme::value(), theme::reset(),  // band-better
        theme::value(), theme::reset(),  // ratio
        theme::value(), theme::reset(),  // ratio-hold
        theme::value(), theme::reset(),  // swapout
        theme::value(), theme::reset(),  // baseline-days
        theme::head(), theme::reset(),   // settings
        theme::head(), theme::reset());  // doctor
}

// "16.0 GB" - formats a plain number of gigabytes (unlike fmt_bytes, which
// takes a byte count).
std::string gb(double value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f GB", value);
    return buf;
}

// Prints one row of the settings table.
void row(const char* key, const std::string& value, const char* what) {
    std::printf("  %s%-14s%s %s%-22s%s %s%s%s\n", theme::dim(), key, theme::reset(),
                theme::value(), value.c_str(), theme::reset(), theme::note(), what,
                theme::reset());
}

}  // namespace

int cmd_settings(const std::vector<std::string>& args) {
    bool as_json = false;
    for (const auto& a : args) {
        if (a == "--json")
            as_json = true;
        else {
            std::fprintf(stderr,
                         "procwarden settings: unknown option %s\n"
                         "usage: procwarden settings [--json]\n",
                         a.c_str());
            return 2;
        }
    }

    const nlohmann::json j = read_home_config();
    Config cfg = Config::defaults();
    cfg.apply_json(j);
    if (auto bad = cfg.validate()) {
        std::fprintf(stderr, "procwarden settings: %s (fix %s)\n", bad->context.c_str(),
                     home_config_path().c_str());
        return 1;
    }

    const auto mem = mem_sample();

    if (as_json) {
        nlohmann::json out = cfg.to_json();
        out["config_path"] = home_config_path();
        if (mem.ok()) {
            out["detected"] = {{"ram_gb", static_cast<double>(mem.value().total) / kGiB},
                               {"used_gb", static_cast<double>(mem.value().used) / kGiB},
                               {"swap_gb", static_cast<double>(mem.value().swap_used) / kGiB},
                               {"cache_gb", static_cast<double>(mem.value().cached) / kGiB}};
        }
        std::printf("%s\n", out.dump(2).c_str());
        return 0;
    }

    std::printf("%sProcWarden settings%s  %s%s%s\n\n", theme::head(), theme::reset(),
                theme::note(), home_config_path().c_str(), theme::reset());

    // Where the numbers come from.
    if (mem.ok()) {
        const double detected = static_cast<double>(mem.value().total) / kGiB;
        const double shown = cfg.ram_capacity_gb > 0.0 ? cfg.ram_capacity_gb : detected;
        std::printf("%sCapacity%s\n", theme::head(), theme::reset());
        row("ram", gb(shown),
            cfg.ram_capacity_gb > 0.0 ? "set by hand - `set ram auto` to detect"
                                      : "auto-detected from hw.memsize");
        char range[64];
        std::snprintf(range, sizeof(range), "%.1f - %.1f GB", cfg.low_gb, cfg.high_gb);
        row("normal range", range,
            cfg.normal_mode == NormalMode::Auto ? "learned from history"
                                                : "manual (learning disabled)");
        std::printf("\n");
    }

    std::printf("%sSessions%s\n", theme::head(), theme::reset());
    char agents[16];
    std::snprintf(agents, sizeof(agents), "%d", cfg.max_active_sessions);
    row("agents", agents, "sessions allowed at the same time (1-64)");
    std::printf("\n");

    std::printf("%sOutput%s\n", theme::head(), theme::reset());
    row("errors", error_level_name(cfg.errors), "quiet | normal | verbose");
    row("alerts", cfg.alerts == Alerts::Quiet ? "quiet"
                          : cfg.alerts == Alerts::Proactive ? "proactive"
                                                            : "balanced",
        "how chatty the reminders are");
    row("notify", cfg.notify ? "on" : "off",
        cfg.notify ? "macOS notification when the band worsens or an action fires"
                   : "no desktop notifications");
    std::printf("\n");

    std::printf("%sPolicy%s\n", theme::head(), theme::reset());
    row("policy", cfg.enforce ? "enforce" : "observe",
        cfg.enforce ? "may pause/kill over-budget sessions"
                    : "logs only - never acts by itself (default)");
    row("cleanup", cfg.cleanup_always_ask ? "always ask" : "?",
        "nothing is deleted without your approval");
    char idle[16];
    std::snprintf(idle, sizeof(idle), "%ds", cfg.idle_seconds);
    row("idle", idle, "a lane counts as idle after this much quiet");
    std::printf("\n");

    std::printf("%sStorage%s\n", theme::head(), theme::reset());
    row("storage", cfg.storage == Storage::Shared ? "shared" : "local",
        cfg.storage == Storage::Shared ? "history ignored, rules committed"
                                       : "whole .procwarden/ git-ignored");
    std::string watch = cfg.watch_opencode ? "opencode" : "";
    if (cfg.watch_sims) watch += watch.empty() ? "sims" : ", sims";
    if (cfg.watch_dev_servers) watch += watch.empty() ? "dev servers" : ", dev servers";
    if (cfg.watch_package_caches) watch += watch.empty() ? "caches" : ", caches";
    row("watch", watch.empty() ? "nothing" : watch, "what counts as your session");
    std::printf("\n");

    std::printf("%sTuning%s\n", theme::head(), theme::reset());
    char sample[16];
    char grace[16];
    char cap[16];
    char growth[32];
    std::snprintf(sample, sizeof(sample), "%dms", cfg.sample_interval_ms);
    std::snprintf(grace, sizeof(grace), "%ds", cfg.grace_ms / 1000);
    std::snprintf(cap, sizeof(cap), "%d%%", cfg.budget_cap_percent);
    std::snprintf(growth, sizeof(growth), "%.1f MB/s", cfg.growth_mb_s);
    row("sample", sample, "how often the daemon looks at the machine");
    row("growth", growth, "what counts as a session growing");
    row("grace", grace, "SIGTERM gets this long before SIGKILL");
    row("budget-cap", cap, "the most of RAM a budget may claim");
    std::printf("\n");

    // When the daemon decides to change its mind: hysteresis, the "N times
    // usual" ratio, swap-out pressure and how far back history reaches.
    std::printf("%sDecisions%s\n", theme::head(), theme::reset());
    char band_worse[16];
    char band_better[16];
    char ratio[16];
    char ratio_hold[16];
    char swapout[24];
    char baseline[16];
    char swapout_what[72];
    std::snprintf(band_worse, sizeof(band_worse), "%d", cfg.band_worse_samples);
    std::snprintf(band_better, sizeof(band_better), "%d", cfg.band_better_samples);
    std::snprintf(ratio, sizeof(ratio), "%.1fx", cfg.ratio_threshold);
    std::snprintf(ratio_hold, sizeof(ratio_hold), "%ds", cfg.ratio_hold_s);
    std::snprintf(swapout, sizeof(swapout), "%d/%d", cfg.swapout_hits, cfg.swapout_window);
    std::snprintf(baseline, sizeof(baseline), "%dd", cfg.baseline_days);
    row("band-worse", band_worse,
        "samples a band must stay worse before it drops");
    row("band-better", band_better,
        "samples before a band recovers (needs the margin too)");
    row("ratio", ratio, "how many times usual before the panel says so");
    row("ratio-hold", ratio_hold, "the ratio must stay this long before it counts");
    std::snprintf(swapout_what, sizeof(swapout_what),
                  "%d swap-outs in the last %d samples push the band up", cfg.swapout_hits,
                  cfg.swapout_window);
    row("swapout", swapout, swapout_what);
    row("baseline-days", baseline, "how far back the normal range looks");
    std::printf("\n");

    std::printf("%sMachine, just measured%s\n", theme::head(), theme::reset());
    if (mem.ok()) {
        const auto& m = mem.value();
        row("ram", gb(static_cast<double>(m.total) / kGiB), "total");
        row("used", gb(static_cast<double>(m.used) / kGiB), "active + wired + compressed");
        row("swap", gb(static_cast<double>(m.swap_used) / kGiB), "out of physical RAM");
        row("cached", gb(static_cast<double>(m.cached) / kGiB), "file cache");
    } else {
        std::printf("  %s(could not read the machine: %s)%s\n", theme::warn(),
                    mem.error().context.c_str(), theme::reset());
    }

    std::printf("\n%schange one with:%s  procwarden set ram 8G | agents 2 | errors verbose | "
                "policy enforce\n",
                theme::note(), theme::reset());
    return 0;
}

int cmd_set(const std::vector<std::string>& args) {
    if (args.empty() || args[0] == "--help" || args[0] == "-h") {
        print_set_usage();
        return args.empty() ? 2 : 0;
    }
    if (args.size() < 2) {
        std::fprintf(stderr, "procwarden set: missing a value for '%s'\n", args[0].c_str());
        print_set_usage();
        return 2;
    }

    const std::string key = args[0];
    const std::string value = args[1];
    if (args.size() > 2) {
        std::fprintf(stderr, "procwarden set: unexpected extra argument '%s'\n", args[2].c_str());
        return 2;
    }

    nlohmann::json j = read_home_config();
    const nlohmann::json old_json = j;  // snapshot for the "(was …)" message
    std::string affects;

    if (key == "ram") {
        double capacity_gb = 0.0;
        if (!parse_ram_gb(value, capacity_gb)) {
            std::fprintf(stderr,
                         "procwarden set: '%s' is not a size\n"
                         "  use a size with a unit (16G, 8192M, 1.5T) or 'auto'\n",
                         value.c_str());
            return 2;
        }
        j["ram_gb"] = capacity_gb;
        affects = capacity_gb > 0.0
                      ? "percentages and bands are computed against " + gb(capacity_gb)
                      : "the capacity is read from the machine again (hw.memsize)";
    } else if (key == "agents") {
        long n = 0;
        if (!parse_int(value, n) || n < 1 || n > 64) {
            std::fprintf(stderr,
                         "procwarden set: agents must be a number from 1 to 64 (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["max_active_sessions"] = n;
        affects = "at most " + std::to_string(n) +
                  (n == 1 ? " session runs at a time" : " sessions run at a time");
    } else if (key == "errors") {
        std::string level = value;
        for (char& c : level) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (level != "quiet" && level != "normal" && level != "verbose") {
            std::fprintf(stderr,
                         "procwarden set: errors must be quiet, normal or verbose (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["errors"] = level;
        affects = level == "quiet"   ? "the log keeps warnings and errors only"
                  : level == "verbose" ? "the log also records every sample decision"
                                       : "the log keeps warnings, errors and info";
    } else if (key == "policy") {
        bool enforce = false;
        if (!parse_bool_word(value, "enforce", "observe", enforce)) {
            std::fprintf(stderr,
                         "procwarden set: policy must be observe or enforce (got '%s')\n"
                         "  observe = the default: ProcWarden only logs what it would do\n",
                         value.c_str());
            return 2;
        }
        j["enforce"] = enforce;
        affects = enforce ? "automatic action still needs RED + pressure + a budget breach"
                          : "ProcWarden will only log its suggestions";
    } else if (key == "alerts") {
        std::string level = value;
        for (char& c : level) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (level != "quiet" && level != "balanced" && level != "proactive") {
            std::fprintf(stderr,
                         "procwarden set: alerts must be quiet, balanced or proactive "
                         "(got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["alerts"] = level;
        affects = level == "quiet"   ? "no reminders unless something breaks"
                  : level == "proactive" ? "speaks up as soon as a lane looks unusual"
                                         : "reminds you when it matters";
    } else if (key == "range") {
        std::string v = value;
        for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (v == "auto") {
            nlohmann::json nr = j.contains("normal_range") && j["normal_range"].is_object()
                                    ? j["normal_range"]
                                    : nlohmann::json::object();
            nr["mode"] = "auto";
            j["normal_range"] = std::move(nr);
            affects = "the normal range is learned from your history again";
        } else {
            const auto dash = v.find('-');
            if (dash == std::string::npos || dash == 0 || dash + 1 >= v.size()) {
                std::fprintf(stderr,
                             "procwarden set: range must look like 5-9 (GB) or auto, "
                             "got '%s'\n",
                             value.c_str());
                return 2;
            }
            const double low = std::strtod(v.substr(0, dash).c_str(), nullptr);
            const double high = std::strtod(v.substr(dash + 1).c_str(), nullptr);
            if (low <= 0.0 || high <= low) {
                std::fprintf(stderr,
                             "procwarden set: range needs 0 < low < high, got '%s'\n",
                             value.c_str());
                return 2;
            }
            j["normal_range"] =
                nlohmann::json{{"mode", "manual"}, {"low_gb", low}, {"high_gb", high}};
            affects = "the panel compares against " + gb(low) + " - " + gb(high) +
                      " (manual)";
        }
    } else if (key == "idle") {
        long seconds = 0;
        if (!parse_int(value, seconds) || seconds < 1 || seconds > 3600) {
            std::fprintf(stderr,
                         "procwarden set: idle must be a number of seconds from 1 to 3600 "
                         "(got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["idle_seconds"] = static_cast<int>(seconds);
        affects = "a lane is idle after " + std::to_string(seconds) +
                  (seconds == 1 ? " second" : " seconds") + " of quiet";
    } else if (key == "cleanup") {
        std::string v = value;
        for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (v != "always-ask" && v != "always_ask" && v != "ask") {
            std::fprintf(stderr,
                         "procwarden set: cleanup can only be 'always-ask'\n"
                         "  cleanup.always_ask cannot be turned off - nothing is ever "
                         "stopped or deleted without your approval\n");
            return 2;
        }
        // Merge, so a custom cleanup.include list survives this command.
        nlohmann::json cleanup =
            j.contains("cleanup") && j["cleanup"].is_object() ? j["cleanup"]
                                                             : nlohmann::json::object();
        cleanup["always_ask"] = true;
        j["cleanup"] = std::move(cleanup);
        affects = "cleanup keeps asking for approval (this cannot be disabled)";
    } else if (key == "notify") {
        bool on = false;
        if (!parse_bool_word(value, "on", "off", on) &&
            !parse_bool_word(value, "true", "false", on)) {
            std::fprintf(stderr, "procwarden set: notify must be on or off (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["notify"] = on;
        affects = on ? "macOS shows a notification when the band gets worse or an action fires"
                     : "no desktop notifications";
    } else if (key == "sample") {
        long ms = 0;
        if (!parse_int(value, ms) || ms < 200 || ms > 60000) {
            std::fprintf(stderr,
                         "procwarden set: sample must be 200..60000 milliseconds (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["sample_interval_ms"] = static_cast<int>(ms);
        affects = "the daemon looks at the machine every " + std::to_string(ms) + " ms";
    } else if (key == "growth") {
        double mb_s = 0.0;
        if (value.empty()) {
            std::fprintf(stderr, "procwarden set: growth needs a number of MB/s\n");
            return 2;
        }
        mb_s = std::strtod(value.c_str(), nullptr);
        if (mb_s < 0.1 || mb_s > 1000.0) {
            std::fprintf(stderr,
                         "procwarden set: growth must be 0.1..1000 MB/s (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["growth_mb_s"] = mb_s;
        char text[96];
        std::snprintf(text, sizeof(text),
                      "a session counts as growing at %.1f MB/s or more", mb_s);
        affects = text;
    } else if (key == "grace") {
        long seconds = 0;
        if (!parse_int(value, seconds) || seconds < 1 || seconds > 3600) {
            std::fprintf(stderr,
                         "procwarden set: grace must be 1..3600 seconds (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["grace_ms"] = static_cast<int>(seconds * 1000);
        affects = "SIGTERM gets " + std::to_string(seconds) +
                  (seconds == 1 ? " second" : " seconds") + " before SIGKILL";
    } else if (key == "budget-cap") {
        long percent = 0;
        if (!parse_int(value, percent) || percent < 1 || percent > 100) {
            std::fprintf(stderr,
                         "procwarden set: budget-cap must be 1..100 percent (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["budget_cap_percent"] = static_cast<int>(percent);
        affects = "a session budget can claim at most " + std::to_string(percent) +
                  "% of RAM";
    } else if (key == "band-worse") {
        long n = 0;
        if (!parse_int(value, n) || n < 1 || n > 100) {
            std::fprintf(stderr,
                         "procwarden set: band-worse must be a number of samples from 1 to 100 "
                         "(got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["band_worse_samples"] = static_cast<int>(n);
        affects = "a band must stay worse for " + std::to_string(n) +
                  (n == 1 ? " sample" : " samples") + " before it drops";
    } else if (key == "band-better") {
        long n = 0;
        if (!parse_int(value, n) || n < 1 || n > 100) {
            std::fprintf(stderr,
                         "procwarden set: band-better must be a number of samples from 1 to 100 "
                         "(got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["band_better_samples"] = static_cast<int>(n);
        affects = "a band recovers after " + std::to_string(n) +
                  (n == 1 ? " sample" : " samples") + " better than the line (plus the margin)";
    } else if (key == "ratio") {
        char* end = nullptr;
        const double v = std::strtod(value.c_str(), &end);
        if (value.empty() || end == nullptr || *end != '\0' || v < 1.0 || v > 10.0) {
            std::fprintf(stderr,
                         "procwarden set: ratio must be a number from 1.0 to 10.0 - how many "
                         "times a session's usual memory it may use before the panel says so "
                         "(got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["ratio_threshold"] = v;
        char text[128];
        std::snprintf(text, sizeof(text),
                      "the panel says 'N times usual' once a session reaches %.1fx", v);
        affects = text;
    } else if (key == "ratio-hold") {
        long seconds = 0;
        if (!parse_int(value, seconds) || seconds < 1 || seconds > 600) {
            std::fprintf(stderr,
                         "procwarden set: ratio-hold must be 1..600 seconds (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["ratio_hold_s"] = static_cast<int>(seconds);
        affects = "a session must stay above the ratio for " + std::to_string(seconds) +
                  (seconds == 1 ? " second" : " seconds") + " before it counts";
    } else if (key == "swapout") {
        // One key, two values: `swapout <hits>/<window>` (e.g. 5/10 = five
        // swap-out samples inside a ten-sample window).
        const auto slash = value.find('/');
        long hits = 0;
        long window = 0;
        const bool well_formed = slash != std::string::npos && slash > 0 &&
                                 parse_int(value.substr(0, slash), hits) &&
                                 parse_int(value.substr(slash + 1), window);
        if (!well_formed || hits < 1 || hits > 20 || window < 1 || window > 20 ||
            hits > window) {
            std::fprintf(stderr,
                         "procwarden set: swapout must be <hits>/<window>, each from 1 to 20 "
                         "and hits <= window (e.g. 5/10); got '%s'\n",
                         value.c_str());
            return 2;
        }
        j["swapout_hits"] = static_cast<int>(hits);
        j["swapout_window"] = static_cast<int>(window);
        affects = std::to_string(hits) + " swap-outs in the last " + std::to_string(window) +
                  " samples push the band up";
    } else if (key == "baseline-days") {
        long days = 0;
        if (!parse_int(value, days) || days < 1 || days > 365) {
            std::fprintf(stderr,
                         "procwarden set: baseline-days must be 1..365 days (got '%s')\n",
                         value.c_str());
            return 2;
        }
        j["baseline_days"] = static_cast<int>(days);
        affects = "the normal range is learned from the last " + std::to_string(days) +
                  (days == 1 ? " day" : " days") + " of history";
    } else {
        std::fprintf(stderr, "procwarden set: unknown setting '%s'\n", key.c_str());
        print_set_usage();
        return 2;
    }

    // Validate the whole file before touching it on disk.
    Config cfg = Config::defaults();
    cfg.apply_json(j);
    if (auto bad = cfg.validate()) {
        std::fprintf(stderr, "procwarden set: %s\n", bad->context.c_str());
        return 1;
    }

    Config before = Config::defaults();
    before.apply_json(old_json);

    if (!write_home_config(j)) {
        std::fprintf(stderr, "procwarden set: cannot write %s\n", home_config_path().c_str());
        return 1;
    }

    Config after = Config::defaults();
    after.apply_json(j);

    auto show = [&](const Config& c) {
        if (key == "ram")
            return c.ram_capacity_gb > 0.0 ? gb(c.ram_capacity_gb) : std::string("auto");
        if (key == "agents") return std::to_string(c.max_active_sessions);
        if (key == "errors") return std::string(error_level_name(c.errors));
        if (key == "alerts")
            return std::string(c.alerts == Alerts::Quiet   ? "quiet"
                               : c.alerts == Alerts::Proactive ? "proactive"
                                                               : "balanced");
        if (key == "range") {
            if (c.normal_mode == NormalMode::Auto) return std::string("auto");
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.1f-%.1f", c.low_gb, c.high_gb);
            return std::string(buf);
        }
        if (key == "idle") return std::to_string(c.idle_seconds) + "s";
        if (key == "cleanup") return std::string("always-ask");
        if (key == "notify") return std::string(c.notify ? "on" : "off");
        if (key == "sample") return std::to_string(c.sample_interval_ms) + "ms";
        if (key == "grace") return std::to_string(c.grace_ms / 1000) + "s";
        if (key == "budget-cap") return std::to_string(c.budget_cap_percent) + "%";
        if (key == "band-worse") return std::to_string(c.band_worse_samples);
        if (key == "band-better") return std::to_string(c.band_better_samples);
        if (key == "ratio-hold") return std::to_string(c.ratio_hold_s) + "s";
        if (key == "swapout")
            return std::to_string(c.swapout_hits) + "/" + std::to_string(c.swapout_window);
        if (key == "baseline-days") return std::to_string(c.baseline_days) + "d";
        if (key == "ratio") {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.1fx", c.ratio_threshold);
            return std::string(buf);
        }
        if (key == "growth") {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.1f MB/s", c.growth_mb_s);
            return std::string(buf);
        }
        return std::string(c.enforce ? "enforce" : "observe");
    };
    const std::string shown = show(after);
    const std::string was = show(before);

    std::string note;
    reload_daemon(note);

    if (shown == was) {
        std::printf("%sok%s  %s = %s\n", theme::ok(), theme::reset(), key.c_str(),
                    shown.c_str());
    } else {
        std::printf("%sok%s  %s = %s  %s(was %s)%s\n", theme::ok(), theme::reset(), key.c_str(),
                    shown.c_str(), theme::dim(), was.c_str(), theme::reset());
    }
    std::printf("    %s%s%s\n", theme::note(), affects.c_str(), theme::reset());
    std::printf("    %s%s%s\n", theme::note(), note.c_str(), theme::reset());
    std::printf("    %ssee all: procwarden settings%s\n", theme::note(), theme::reset());
    return 0;
}

}  // namespace pw
