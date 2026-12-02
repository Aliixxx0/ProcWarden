#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "cli.hpp"
#include "theme.hpp"
#include "pw/config.hpp"
#include "pw/core/registry.hpp"
#include "pw/ipc/protocol.hpp"
#include "pw/os/mem.hpp"
#include "pw/os/msgq.hpp"
#include "pw/os/shm.hpp"

// `procwarden doctor` - one command that answers "why is this not working?".
// It reads state only; nothing here starts, stops or changes anything.
//
//   procwarden doctor           human report, coloured
//   procwarden doctor --json    the same as JSON (for the IDE / scripts)
//
// Exit status: 0 when nothing failed (warnings are allowed), 1 otherwise.

namespace pw {
namespace {

enum class Grade { Ok, Warn, Fail };

struct Check {
    Grade grade;
    std::string name;
    std::string detail;
};

uint64_t now_usec() {
    struct timeval tv {};
    gettimeofday(&tv, nullptr);
    return static_cast<uint64_t>(tv.tv_sec) * 1000000ull +
           static_cast<uint64_t>(tv.tv_usec);
}

// Whole days from `date` (YYYY-MM-DD) to today; negative when it is ahead.
int days_since(const std::string& date) {
    struct tm tm {};
    if (strptime(date.c_str(), "%Y-%m-%d", &tm) == nullptr) return -1;
    const time_t then = mktime(&tm);
    const time_t now = time(nullptr);
    return static_cast<int>(std::difftime(now, then) / 86400.0);
}

double free_percent(const std::string& path) {
    struct statfs st {};
    if (statfs(path.c_str(), &st) != 0 || st.f_blocks == 0) return -1.0;
    const double total = static_cast<double>(st.f_blocks) * st.f_bsize;
    const double free = static_cast<double>(st.f_bavail) * st.f_bsize;
    return 100.0 * free / total;
}

std::string grade_text(Grade g) {
    switch (g) {
        case Grade::Ok: return "ok";
        case Grade::Warn: return "warn";
        case Grade::Fail: return "fail";
    }
    return "?";
}

const char* grade_color(Grade g) {
    switch (g) {
        case Grade::Ok: return theme::ok();
        case Grade::Warn: return theme::warn();
        case Grade::Fail: return theme::bad();
    }
    return "";
}

}  // namespace

int cmd_doctor(const std::vector<std::string>& args) {
    bool as_json = false;
    for (const auto& a : args) {
        if (a == "--json") {
            as_json = true;
        } else {
            std::fprintf(stderr, "procwarden doctor: unknown option %s\n", a.c_str());
            return 2;
        }
    }

    std::vector<Check> checks;

    // 1. graphify: the hard prerequisite for install (its report feeds the panel).
    const std::string graphify = which_command("graphify");
    checks.push_back({graphify.empty() ? Grade::Fail : Grade::Ok, "graphify library",
                      graphify.empty() ? "not on PATH - install it first: "
                                         "python3 -m pip install graphify"
                                       : graphify});
    const std::filesystem::path report =
        std::filesystem::current_path() / "graphify-out" / "GRAPH_REPORT.md";
    checks.push_back({std::filesystem::exists(report) ? Grade::Ok : Grade::Warn,
                      "project graph",
                      std::filesystem::exists(report)
                          ? report.string()
                          : "no graphify-out/ yet - run: graphify update ."});

    // 2. The daemon and the two IPC objects it owns.
    auto client = Client::connect(true);
    if (!client.ok()) {
        checks.push_back({Grade::Fail, "daemon", client.error().context +
                                                     " - start it: procwardend &"});
    } else {
        StatusTable t {};
        if (client.value().refresh(t) && t.sys.total > 0) {
            const double age_s = static_cast<double>(now_usec() - t.header.t_usec) / 1e6;
            char detail[160];
            std::snprintf(detail, sizeof(detail),
                          "running, sample %u, %.1f s old, mode=%s", t.header.sample_no,
                          age_s < 0.0 ? 0.0 : age_s, t.sys.enforce ? "enforce" : "observe");
            checks.push_back({age_s > 5.0 ? Grade::Warn : Grade::Ok, "daemon", detail});
        } else {
            checks.push_back({Grade::Fail, "daemon", "reachable but has no sample yet"});
        }
    }

    auto keys = ipc_keys();
    if (!keys.ok()) {
        checks.push_back({Grade::Fail, "ipc keys", keys.error().context});
    } else {
        auto q = MsgQueue::open(keys.value().queue_key);
        if (q.ok()) {
            char detail[96];
            std::snprintf(detail, sizeof(detail), "queue open, msg_qbytes=%zu bytes",
                          q.value().qbytes());
            checks.push_back({Grade::Ok, "message queue", detail});
        } else {
            checks.push_back({Grade::Fail, "message queue",
                              "not found (daemon down) - key " +
                                  std::to_string(keys.value().queue_key)});
        }
        auto shm = ShmSegment::open(keys.value().shm_key);
        checks.push_back({shm.ok() ? Grade::Ok : Grade::Warn, "status table",
                          shm.ok() ? std::to_string(shm.value().size()) + " bytes"
                                   : "not found (daemon down)"});
    }

    // 3. Configuration: it loads, and it validates.
    auto cfg = Config::load("");
    if (!cfg.ok()) {
        checks.push_back({Grade::Fail, "config", cfg.error().context});
    } else if (auto bad = cfg.value().validate()) {
        checks.push_back({Grade::Fail, "config",
                          bad->context + " - fix " + procwarden_home() + "/config.json"});
    } else {
        char detail[160];
        std::snprintf(detail, sizeof(detail),
                      "%s: ram=%s agents=%d errors=%s policy=%s",
                      (std::filesystem::exists(procwarden_home() + "/config.json")
                           ? "loaded"
                           : "defaults"),
                      cfg.value().ram_capacity_gb > 0.0
                          ? std::to_string(cfg.value().ram_capacity_gb).c_str()
                          : "auto",
                      cfg.value().max_active_sessions,
                      error_level_name(cfg.value().errors),
                      cfg.value().enforce ? "enforce" : "observe");
        checks.push_back({Grade::Ok, "config", detail});
    }

    // 4. History: the baselines need it.
    {
        const std::filesystem::path dir = procwarden_home() + "/history";
        std::string oldest;
        std::string newest;
        int files = 0;
        std::error_code ec;
        if (std::filesystem::exists(dir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file()) continue;
                const std::string name = entry.path().filename().string();
                if (name.size() < 12 || name.compare(name.size() - 6, 6, ".jsonl") != 0)
                    continue;
                ++files;
                const std::string day = name.substr(0, 10);
                if (oldest.empty() || day < oldest) oldest = day;
                if (newest.empty() || day > newest) newest = day;
            }
        }
        if (files == 0) {
            checks.push_back({Grade::Warn, "history",
                              "no samples yet - the normal range stays manual for now"});
        } else {
            const int age = days_since(newest);
            char detail[160];
            std::snprintf(detail, sizeof(detail), "%d files, %s .. %s (%d days old)", files,
                          oldest.c_str(), newest.c_str(), age < 0 ? 0 : age);
            checks.push_back({age > 30 ? Grade::Warn : Grade::Ok, "history", detail});
        }
    }

    // 5. Registry: what a restart would restore.
    {
        auto reg = Registry::load(procwarden_home() + "/registry.json");
        if (!reg.ok()) {
            checks.push_back({Grade::Warn, "registry", reg.error().context});
        } else {
            checks.push_back({Grade::Ok, "registry",
                              std::to_string(reg.value().entries.size()) +
                                  (reg.value().entries.size() == 1
                                       ? " session would be restored"
                                       : " sessions would be restored")});
        }
    }

    // 6. Disk: cleanup needs room to move files around.
    {
        const double pct = free_percent("/");
        if (pct < 0.0) {
            checks.push_back({Grade::Warn, "disk space", "could not read statfs(/)"});
        } else {
            char detail[96];
            std::snprintf(detail, sizeof(detail), "%.0f%% free on /", pct);
            checks.push_back({pct < 3.0   ? Grade::Fail
                              : pct < 10.0 ? Grade::Warn
                                           : Grade::Ok,
                              "disk space", detail});
        }
    }

    // 7. The launchd agent that keeps the daemon alive.
    {
        const std::string plist =
            home_dir() + "/Library/LaunchAgents/com.procwarden.daemon.plist";
        const bool exists = std::filesystem::exists(plist);
        checks.push_back({exists ? Grade::Ok : Grade::Warn, "launch agent",
                          exists ? plist : "not installed - run: procwarden install"});
    }

    // 8. Memory, straight from the machine (this is what the panel shows).
    {
        auto mem = mem_sample();
        if (!mem.ok()) {
            checks.push_back({Grade::Fail, "memory", mem.error().context});
        } else {
            char detail[160];
            std::snprintf(detail, sizeof(detail),
                          "%.1f GiB used of %.1f GiB, swap %.1f GiB, cache %.1f GiB, "
                          "pressure %s",
                          static_cast<double>(mem.value().used) / (1024.0 * 1024 * 1024),
                          static_cast<double>(mem.value().total) / (1024.0 * 1024 * 1024),
                          static_cast<double>(mem.value().swap_used) / (1024.0 * 1024 * 1024),
                          static_cast<double>(mem.value().cached) / (1024.0 * 1024 * 1024),
                          pressure_name(mem.value().pressure_level));
            checks.push_back({Grade::Ok, "memory", detail});
        }
    }

    int ok_count = 0;
    int warn_count = 0;
    int fail_count = 0;
    for (const auto& c : checks) {
        if (c.grade == Grade::Ok) ++ok_count;
        else if (c.grade == Grade::Warn) ++warn_count;
        else ++fail_count;
    }

    if (as_json) {
        nlohmann::json out;
        out["ok"] = ok_count;
        out["warn"] = warn_count;
        out["fail"] = fail_count;
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& c : checks) {
            arr.push_back({{"check", c.name},
                           {"status", grade_text(c.grade)},
                           {"detail", c.detail}});
        }
        out["checks"] = std::move(arr);
        std::printf("%s\n", out.dump(2).c_str());
        return fail_count == 0 ? 0 : 1;
    }

    std::printf("%sProcWarden doctor%s  %s%s%s\n\n", theme::head(), theme::reset(),
                theme::note(), std::filesystem::current_path().string().c_str(),
                theme::reset());
    for (const auto& c : checks) {
        std::printf("  %s%-4s%s %-16s %s%s%s\n", grade_color(c.grade),
                    grade_text(c.grade).c_str(), theme::reset(), c.name.c_str(),
                    theme::note(), c.detail.c_str(), theme::reset());
    }
    std::printf("\n%s%d ok, %d warning%s, %d failed%s\n",
                fail_count > 0 ? theme::bad() : (warn_count > 0 ? theme::warn() : theme::ok()),
                ok_count, warn_count, warn_count == 1 ? "" : "s", fail_count, theme::reset());
    if (fail_count > 0)
        std::printf("%sfix the failed lines above and run it again%s\n", theme::note(),
                    theme::reset());
    return fail_count == 0 ? 0 : 1;
}

}  // namespace pw
