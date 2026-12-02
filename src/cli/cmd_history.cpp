#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "cli.hpp"
#include "pw/core/baseline.hpp"
#include "theme.hpp"

// `procwarden history` - what the baselines are actually looking at.
//
//   procwarden history [--days N] [--json] [--project DIR]
//
// Reads the JSONL the daemon appends every 10 s (spec section 3.1) and shows
// the distribution plus a chart, so "learning your normal range" is visible
// instead of magic. Read-only: it never writes or rewrites a file.

namespace pw {
namespace {

struct Sample {
    uint64_t t_sec = 0;
    double used_gb = 0.0;
    double swap_gb = 0.0;
};

// "2026-11-30" for `days` days ago (history files are named YYYY-MM-DD.jsonl).
std::string iso_date_days_ago(int days) {
    const time_t now = time(nullptr) - static_cast<time_t>(days) * 86400;
    struct tm tm {};
    localtime_r(&now, &tm);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}

std::string fmt_time(double epoch_sec, bool with_date) {
    const time_t t = static_cast<time_t>(epoch_sec);
    struct tm tm {};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof(buf), with_date ? "%b %d" : "%H:%M", &tm);
    return buf;
}

// One `key    value    (what it means)` line of the report.
void line(const char* key, const std::string& value, const std::string& what) {
    std::printf("  %s%-13s%s %s%-46s%s %s%s%s\n", theme::dim(), key, theme::reset(),
                theme::value(), value.c_str(), theme::reset(), theme::note(), what.c_str(),
                theme::reset());
}

}  // namespace

int cmd_history(const std::vector<std::string>& args) {
    int days = 7;
    bool as_json = false;
    std::string project;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--json") {
            as_json = true;
        } else if (a == "--days" && i + 1 < args.size()) {
            days = std::atoi(args[++i].c_str());
            if (days < 1 || days > 3650) {
                std::fprintf(stderr, "procwarden history: --days must be 1..3650\n");
                return 2;
            }
        } else if (a == "--project" && i + 1 < args.size()) {
            project = args[++i];
        } else {
            std::fprintf(stderr,
                         "procwarden history: unknown option %s\n"
                         "usage: procwarden history [--days N] [--json] [--project DIR]\n",
                         a.c_str());
            return 2;
        }
    }

    const std::filesystem::path dir =
        project.empty() ? std::filesystem::path(procwarden_home() + "/history")
                        : std::filesystem::path(project) / ".procwarden" / "history";

    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) {
        std::fprintf(stderr,
                     "procwarden history: no history yet (%s)\n"
                     "  start one with: procwarden run -- <command>\n",
                     dir.string().c_str());
        return 1;
    }

    // File names are dates, so they sort and compare lexicographically.
    const std::string oldest_allowed = iso_date_days_ago(days);
    std::vector<std::string> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().string();
        if (name.size() < 11 || name.compare(name.size() - 6, 6, ".jsonl") != 0) continue;
        if (name.substr(0, 10) < oldest_allowed) continue;
        files.push_back(name);
    }
    std::sort(files.begin(), files.end());

    std::vector<Sample> samples;
    samples.reserve(1024);
    for (const auto& name : files) {
        std::ifstream in(dir / name);
        if (!in) continue;
        std::string line_text;
        while (std::getline(in, line_text)) {
            if (line_text.empty()) continue;
            try {
                const auto j = nlohmann::json::parse(line_text);
                Sample s;
                s.t_sec = static_cast<uint64_t>(j.value("t", 0.0));
                s.used_gb = j.value("used_gb", 0.0);
                s.swap_gb = j.value("swap_gb", 0.0);
                if (s.t_sec > 0 && s.used_gb > 0.0) samples.push_back(s);
            } catch (const std::exception&) {
                // a corrupt line does not invalidate the rest of the file
            }
        }
    }

    if (samples.empty()) {
        std::fprintf(stderr,
                     "procwarden history: %zu file(s) but no samples in the last %d day(s)\n",
                     files.size(), days);
        return 1;
    }

    double min_used = samples.front().used_gb;
    double max_used = samples.front().used_gb;
    double sum_used = 0.0;
    double max_swap = 0.0;
    for (const auto& s : samples) {
        min_used = std::min(min_used, s.used_gb);
        max_used = std::max(max_used, s.used_gb);
        sum_used += s.used_gb;
        max_swap = std::max(max_swap, s.swap_gb);
    }
    const double avg_used = sum_used / static_cast<double>(samples.size());

    // What the baselines would conclude from exactly this data.
    std::vector<double> used_only;
    used_only.reserve(samples.size());
    for (const auto& s : samples) used_only.push_back(s.used_gb);
    const auto cfg = Config::load(project);
    const Config c = cfg.ok() ? cfg.value() : Config::defaults();
    const NormalRange range = normal_range(used_only, c);

    std::vector<double> used_series = used_only;
    std::vector<double> swap_series;
    swap_series.reserve(samples.size());
    for (const auto& s : samples) swap_series.push_back(s.swap_gb);

    const std::string first_day = files.front().substr(0, 10);
    const std::string last_day = files.back().substr(0, 10);

    if (as_json) {
        nlohmann::json out;
        out["days"] = days;
        out["files"] = static_cast<int>(files.size());
        out["samples"] = static_cast<int>(samples.size());
        out["first"] = first_day;
        out["last"] = last_day;
        out["used_gb"] = {{"min", min_used}, {"avg", avg_used}, {"max", max_used}};
        out["swap_gb"] = {{"max", max_swap}};
        out["range"] = {{"low_gb", range.low_gb},
                        {"high_gb", range.high_gb},
                        {"mode", c.normal_mode == NormalMode::Auto ? "auto" : "manual"},
                        {"learned", range.have_data}};
        nlohmann::json series = nlohmann::json::array();
        const std::size_t step = std::max<std::size_t>(1, samples.size() / 120);
        for (std::size_t i = 0; i < samples.size(); i += step)
            series.push_back({static_cast<double>(samples[i].t_sec), samples[i].used_gb,
                              samples[i].swap_gb});
        out["series"] = std::move(series);
        std::printf("%s\n", out.dump(2).c_str());
        return 0;
    }

    std::printf("%sProcWarden history%s  last %d day(s)\n\n", theme::head(), theme::reset(),
                days);
    line("directory", dir.string().c_str(), "written by the daemon every 10 s");
    line("files", std::to_string(files.size()), (first_day + " .. " + last_day).c_str());

    char used_text[96];
    std::snprintf(used_text, sizeof(used_text), "min %.1f  avg %.1f  max %.1f GB", min_used,
                  avg_used, max_used);
    line("used", used_text, std::to_string(samples.size()) + " samples");

    char range_text[64];
    std::snprintf(range_text, sizeof(range_text), "%.1f - %.1f GB", range.low_gb,
                  range.high_gb);
    line("normal range", range_text,
         range.have_data ? "learned from these samples"
                         : "manual - learning needs 24 h of history");

    char swap_text[64];
    std::snprintf(swap_text, sizeof(swap_text), "max %.1f GB", max_swap);
    line("swap", swap_text, "page-outs peak here");

    std::printf("\n%schart%s  %s .. %s\n", theme::head(), theme::reset(),
                fmt_time(static_cast<double>(samples.front().t_sec), true).c_str(),
                fmt_time(static_cast<double>(samples.back().t_sec), true).c_str());
    std::printf("  %sused%s %s  %.1f .. %.1f GB\n", theme::band_color(Band::Orange),
                theme::reset(), theme::sparkline(used_series, 60).c_str(), min_used, max_used);
    std::printf("  %sswap%s %s  0 .. %.1f GB\n", theme::accent(), theme::reset(),
                theme::sparkline(swap_series, 60).c_str(), max_swap);

    std::printf("\n%swhat the daemon concludes from this:%s\n", theme::head(),
                theme::reset());
    char conclusion[96];
    std::snprintf(conclusion, sizeof(conclusion), "%.1f - %.1f GB", range.low_gb,
                  range.high_gb);
    line("normal range", conclusion,
         range.have_data ? "learned (auto)" : "still manual - not enough history");
    return 0;
}

}  // namespace pw
