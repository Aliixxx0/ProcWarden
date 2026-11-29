// tools/eval.cpp - Phase 13 evaluation of the decision engine.
//
// Reads one or more CSV files produced by `procwardend --record FILE` and
// reports, for every file:
//   * false and missed triggers of (a) the pure percentage rule and (b) the
//     combined rule (percentage + kernel pressure + swap-outs), judged against
//     a ground truth of pressure >= warning or a swap-out in that sample;
//   * overshoot for a known leak rate (--rates 10,50,100 maps files in order);
//   * the share of escapes the daemon reported, against `<file>.escapes`
//     written by the scenario that spawned them.
//
// Usage: pw-eval [--rates 10,50,100] [--markdown] file.csv [file.csv ...]

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "pw/core/decision.hpp"
#include "pw/ipc/status_table.hpp"

namespace {

struct Row {
    double t = 0.0;
    double used = 0.0;
    double total = 0.0;
    double swap = 0.0;
    double normal_high = 0.0;
    int pressure = 1;
    bool swapout = false;
    std::string band;
    int actions = 0;
    double escaped = 0.0;
    double members = 0.0;
};

struct FileStats {
    std::string name;
    int rows = 0;
    int false_pct = 0;
    int miss_pct = 0;
    int false_comb = 0;
    int miss_comb = 0;
    int gt_samples = 0;
    int comb_fires = 0;
    double peak_used = 0.0;
    double normal_high = 0.0;
    double first_used = 0.0;
    double duration_s = 0.0;
    double reaction_s = -1.0;
    int leak_mb_s = 0;
    double overshoot_gb = 0.0;
    double growth_gb = 0.0;
    bool have_escapes = false;
    double escaped_max = 0.0;
    double escape_truth = 0.0;
};

int rank_of_band(const std::string& name) {
    if (name == "GREEN") return 0;
    if (name == "YELLOW") return 1;
    if (name == "ORANGE") return 2;
    if (name == "RED") return 3;
    return 0;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

bool read_csv(const std::string& path, std::vector<Row>& rows) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const std::vector<std::string> f = split(line, ',');
        // t,used,total,swap,normal_high,pressure,swapout,band,actions,escaped,members
        if (f.size() < 11 || f[0] == "t") continue;
        Row r;
        r.t = std::atof(f[0].c_str());
        r.used = std::atof(f[1].c_str());
        r.total = std::atof(f[2].c_str());
        r.swap = std::atof(f[3].c_str());
        r.normal_high = std::atof(f[4].c_str());
        r.pressure = std::atoi(f[5].c_str());
        r.swapout = std::atoi(f[6].c_str()) != 0;
        r.band = f[7];
        r.actions = std::atoi(f[8].c_str());
        r.escaped = std::atof(f[9].c_str());
        r.members = std::atof(f[10].c_str());
        rows.push_back(r);
    }
    return !rows.empty();
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> files;
    std::vector<int> rates;
    bool markdown = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--rates" && i + 1 < argc) {
            for (const std::string& part : split(argv[++i], ','))
                rates.push_back(std::atoi(part.c_str()));
        } else if (arg == "--markdown") {
            markdown = true;
        } else {
            files.push_back(arg);
        }
    }
    if (files.empty()) {
        std::fprintf(stderr,
                     "usage: pw-eval [--rates 10,50,100] [--markdown] file.csv ...\n");
        return 2;
    }

    std::vector<FileStats> all;
    for (std::size_t fi = 0; fi < files.size(); ++fi) {
        std::vector<Row> rows;
        if (!read_csv(files[fi], rows)) {
            std::fprintf(stderr, "pw-eval: %s: no samples\n", files[fi].c_str());
            continue;
        }

        FileStats s;
        s.name = files[fi];
        s.rows = static_cast<int>(rows.size());
        s.first_used = rows.front().used;
        s.duration_s = rows.back().t - rows.front().t;
        if (static_cast<std::size_t>(fi) < rates.size()) s.leak_mb_s = rates[fi];

        for (const auto& r : rows) {
            s.peak_used = std::max(s.peak_used, r.used);
            s.normal_high = std::max(s.normal_high, r.normal_high);
            s.escaped_max = std::max(s.escaped_max, r.escaped);

            // Ground truth: the kernel itself complained.
            const bool gt = r.pressure >= 2 || r.swapout;
            if (gt) ++s.gt_samples;

            // (a) pure percentage rule.
            const double avail_pct =
                r.total > 0.0 ? 100.0 * (r.total - r.used) / r.total : 100.0;
            const int pct_band = pw::band_rank(pw::band_from_available(avail_pct));
            // (b) combined rule, as published (kernel signals + hysteresis).
            const int comb_band = rank_of_band(r.band);

            const bool pct_fire = pct_band >= 2;
            const bool comb_fire = comb_band >= 2;
            if (comb_fire && ++s.comb_fires == 1 && s.reaction_s < 0.0)
                s.reaction_s = r.t - rows.front().t;

            if (pct_fire && !gt) ++s.false_pct;
            if (!pct_fire && gt) ++s.miss_pct;
            if (comb_fire && !gt) ++s.false_comb;
            if (!comb_fire && gt) ++s.miss_comb;
        }

        // Overshoot: how far the machine went above the learned normal range
        // while this workload ran, plus the raw growth this run added.
        s.overshoot_gb = std::max(0.0, s.peak_used - s.normal_high);
        s.growth_gb = s.peak_used - s.first_used;

        const std::string truth = files[fi].substr(0, files[fi].size() - 4) + ".escapes";
        std::ifstream in(truth);
        if (in >> s.escape_truth) s.have_escapes = true;

        all.push_back(s);
    }

    if (all.empty()) {
        std::fprintf(stderr, "pw-eval: nothing to evaluate\n");
        return 1;
    }

    const auto pct = [](int part, int whole) {
        return whole == 0 ? 0.0 : 100.0 * static_cast<double>(part) / whole;
    };

    if (markdown) {
        std::printf(
            "| file | leak rate | samples | peak used | growth | overshoot | stress | "
            "pct false/missed | comb false/missed | escapes |\n");
        std::printf("|---|---|---|---|---|---|---|---|---|---|\n");
    } else {
        std::printf("%-28s %6s %8s %7s %7s %8s %7s %20s %20s %7s\n", "file", "MB/s",
                    "samples", "peak", "growth", "overshoot", "stress", "pct false/missed",
                    "comb false/missed", "escapes");
    }

    for (const auto& s : all) {
        const std::string name =
            s.name.size() > 27 ? s.name.substr(s.name.size() - 27) : s.name;
        char rate[16];
        if (s.leak_mb_s > 0)
            std::snprintf(rate, sizeof(rate), "%d", s.leak_mb_s);
        else
            std::snprintf(rate, sizeof(rate), "-");
        char escapes[16];
        if (s.have_escapes && s.escape_truth > 0.0)
            std::snprintf(escapes, sizeof(escapes), "%.0f%%",
                          std::min(100.0, 100.0 * s.escaped_max / s.escape_truth));
        else
            std::snprintf(escapes, sizeof(escapes), "%d", static_cast<int>(s.escaped_max));

        if (markdown)
            std::printf(
                "| %s | %s | %d | %.2f G | %+.2f G | %+.2f G | %d | %d (%.1f%%) / %d "
                "(%.1f%%) | %d (%.1f%%) / %d (%.1f%%) | %s |\n",
                name.c_str(), rate, s.rows, s.peak_used, s.growth_gb, s.overshoot_gb,
                s.gt_samples, s.false_pct, pct(s.false_pct, s.rows), s.miss_pct,
                pct(s.miss_pct, s.rows), s.false_comb, pct(s.false_comb, s.rows),
                s.miss_comb, pct(s.miss_comb, s.rows), escapes);
        else
            std::printf(
                "%-28s %6s %8d %6.2fG %+6.2fG %+7.2fG %7d %9d(%4.1f%%)/%3d(%4.1f%%) "
                "%9d(%4.1f%%)/%3d(%4.1f%%) %7s\n",
                name.c_str(), rate, s.rows, s.peak_used, s.growth_gb, s.overshoot_gb,
                s.gt_samples, s.false_pct, pct(s.false_pct, s.rows), s.miss_pct,
                pct(s.miss_pct, s.rows), s.false_comb, pct(s.false_comb, s.rows),
                s.miss_comb, pct(s.miss_comb, s.rows), escapes);
    }

    int total_rows = 0, total_gt = 0, total_false_comb = 0, total_miss_comb = 0,
        total_comb_fire = 0;
    for (const auto& s : all) {
        total_rows += s.rows;
        total_gt += s.gt_samples;
        total_false_comb += s.false_comb;
        total_miss_comb += s.miss_comb;
        total_comb_fire += s.comb_fires;
    }
    const int true_pos = total_comb_fire - total_false_comb;
    std::printf(
        "\ncombined rule: %d samples, %d ground-truth triggers, %d fires, %d false, %d "
        "missed (precision %.1f%%, recall %.1f%%)\n",
        total_rows, total_gt, total_comb_fire, total_false_comb, total_miss_comb,
        pct(true_pos, total_comb_fire), pct(total_gt - total_miss_comb, total_gt));
    if (total_gt == 0)
        std::printf(
            "note: the kernel never raised pressure or swapped a page in these windows, "
            "so there is nothing to miss; recall is only meaningful when a recording "
            "contains at least one stress sample.\n");
    return 0;
}
