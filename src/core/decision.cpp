#include "pw/core/decision.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace pw {
namespace {

// Half-open available-memory bands from the brief (section Phase 9).
constexpr double kGreenAvail = 40.0;
constexpr double kYellowAvail = 20.0;
constexpr double kOrangeAvail = 10.0;

double threshold_for_rank(int rank) {
    switch (rank) {
        case 0: return kGreenAvail;
        case 1: return kYellowAvail;
        case 2: return kOrangeAvail;
        default: return 0.0;
    }
}

}  // namespace

int band_rank(Band b) {
    switch (b) {
        case Band::Green: return 0;
        case Band::Yellow: return 1;
        case Band::Orange: return 2;
        case Band::Red: return 3;
    }
    return 0;
}

Band band_from_rank(int rank) {
    switch (std::clamp(rank, 0, 3)) {
        case 0: return Band::Green;
        case 1: return Band::Yellow;
        case 2: return Band::Orange;
        default: return Band::Red;
    }
}

Band band_from_available(double available_pct) {
    if (available_pct >= kGreenAvail) return Band::Green;
    if (available_pct >= kYellowAvail) return Band::Yellow;
    if (available_pct >= kOrangeAvail) return Band::Orange;
    return Band::Red;
}

GrowthStats growth_stats(const std::vector<std::pair<uint64_t, double>>& points_gb,
                         const Config& cfg) {
    GrowthStats g;
    if (points_gb.size() < 3) return g;

    // Least-squares slope in GB/s using the sample timestamps.
    const double t0 = static_cast<double>(points_gb.front().first) / 1e6;
    double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
    const double n = static_cast<double>(points_gb.size());
    for (const auto& p : points_gb) {
        const double x = static_cast<double>(p.first) / 1e6 - t0;
        const double y = p.second;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }
    const double denom = n * sxx - sx * sx;
    if (denom > 1e-12) {
        const double slope_gb_s = (n * sxy - sx * sy) / denom;
        g.mb_per_s = slope_gb_s * 1024.0;
    }

    g.rise_mb = (points_gb.back().second - points_gb.front().second) * 1024.0;

    int positive = 0;
    for (std::size_t i = 1; i < points_gb.size(); ++i)
        if (points_gb[i].second > points_gb[i - 1].second) ++positive;
    g.positive_fraction =
        static_cast<double>(positive) / static_cast<double>(points_gb.size() - 1);

    g.growing = g.mb_per_s >= cfg.growth_mb_s && g.rise_mb >= cfg.growth_rise_mb &&
                g.positive_fraction >= cfg.growth_positive;
    return g;
}

Decision decide(DecisionState& state, const DecisionInput& in, const Config& cfg) {
    Decision out;

    const double gib = 1024.0 * 1024.0 * 1024.0;
    const double total_gb = static_cast<double>(in.total) / gib;
    const double used_gb = static_cast<double>(in.used) / gib;
    const double available_pct =
        total_gb > 0.0 ? std::max(0.0, 100.0 * (total_gb - used_gb) / total_gb) : 100.0;

    Band candidate = band_from_available(available_pct);
    std::string reason = "available " + std::to_string(static_cast<int>(available_pct)) + "%";

    // Kernel pressure can only make the band worse.
    if (in.pressure_level >= 4) {
        candidate = Band::Red;
        reason = "kernel pressure critical";
    } else if (in.pressure_level >= 2 && band_rank(candidate) < band_rank(Band::Orange)) {
        candidate = Band::Orange;
        reason = "kernel pressure warning";
    }

    // Swap-out rule: >= N samples with page-outs in the last W samples raises
    // the band to at least YELLOW.
    state.swapouts.push_back(in.swapout_this_sample);
    while (static_cast<int>(state.swapouts.size()) > cfg.swapout_window)
        state.swapouts.pop_front();
    const int hits = static_cast<int>(std::count(state.swapouts.begin(), state.swapouts.end(), true));
    if (hits >= cfg.swapout_hits && band_rank(candidate) < band_rank(Band::Yellow)) {
        candidate = Band::Yellow;
        reason = "swap-outs " + std::to_string(hits) + "/" +
                 std::to_string(cfg.swapout_window);
    }

    // Hysteresis: 3 worse samples to drop one band; 10 better samples with a
    // 5-point margin over the next boundary to recover one band.
    int current = band_rank(state.band);
    const int cand_rank = band_rank(candidate);
    if (cand_rank > current) {
        state.better_count = 0;
        if (++state.worse_count >= cfg.band_worse_samples) {
            current = std::min(current + 1, 3);
            state.worse_count = 0;
        }
    } else if (cand_rank < current) {
        state.worse_count = 0;
        const double needed = threshold_for_rank(current - 1) + cfg.band_margin_points;
        if (available_pct + 1e-9 >= needed) {
            if (++state.better_count >= cfg.band_better_samples) {
                current = std::max(current - 1, 0);
                state.better_count = 0;
            }
        } else {
            state.better_count = 0;
        }
    } else {
        state.worse_count = 0;
        state.better_count = 0;
    }

    if (in.pressure_level >= 4) current = 3;

    state.band = band_from_rank(current);
    out.band = state.band;
    out.reason = reason;

    // Per-session cooldown: a victim is not chosen again for N samples.
    for (auto it = state.cooldown.begin(); it != state.cooldown.end();) {
        if (--it->second <= 0)
            it = state.cooldown.erase(it);
        else
            ++it;
    }

    // Budget: min(user budget, 25% of RAM); three consecutive samples above it.
    std::map<int32_t, bool> over_budget;
    std::map<int32_t, double> effective_budget_gb;
    for (const auto& s : in.sessions) {
        double budget_gb = 0.0;
        if (s.budget_bytes > 0) {
            budget_gb = static_cast<double>(s.budget_bytes) / gib;
            budget_gb = std::min(budget_gb, total_gb * static_cast<double>(cfg.budget_cap_percent) / 100.0);
        }
        effective_budget_gb[s.id] = budget_gb;
        const bool above = budget_gb > 0.0 && s.footprint_gb > budget_gb;
        int& streak = state.budget_streak[s.id];
        streak = above ? streak + 1 : 0;
        over_budget[s.id] = streak >= 3;
    }

    std::set<int32_t> previewed;
    auto add_preview = [&](ActionKind kind, const SessionLoad& s, const std::string& why) {
        if (previewed.count(s.id) != 0) return;
        previewed.insert(s.id);
        Action a;
        a.kind = kind;
        a.sess_id = s.id;
        a.label = s.label;
        a.reason = why;
        a.bytes = static_cast<uint64_t>(std::max(0.0, s.footprint_gb) * gib);
        out.would.push_back(std::move(a));
    };
    auto add_action = [&](ActionKind kind, const SessionLoad& s, const std::string& why) {
        Action a;
        a.kind = kind;
        a.sess_id = s.id;
        a.label = s.label;
        a.reason = why;
        a.bytes = static_cast<uint64_t>(std::max(0.0, s.footprint_gb) * gib);
        out.actions.push_back(std::move(a));
    };

    // Any band: an abandoned session is only ever suggested.
    for (const auto& s : in.sessions) {
        if (!s.owner_alive)
            add_preview(ActionKind::WouldTerminate, s, "launcher is gone");
    }

    const int rank = band_rank(state.band);
    if (rank >= band_rank(Band::Orange)) {
        // ORANGE or worse: pause pausable sessions that are still growing.
        for (const auto& s : in.sessions) {
            if (!s.pausable || !s.growing) continue;
            if (state.cooldown.count(s.id) != 0) continue;
            add_preview(ActionKind::WouldPause, s, "growing above usual");
            if (in.enforce) {
                add_action(ActionKind::Pause, s, "growing above usual");
                state.cooldown[s.id] = cfg.victim_cooldown_samples + 1;
            }
        }
    }

    if (rank == band_rank(Band::Red) && in.pressure_level >= 2) {
        // RED + pressure warning: terminate the largest over-budget session.
        // No session over budget -> no automatic kill.
        const SessionLoad* victim = nullptr;
        double best_excess = 0.0;
        for (const auto& s : in.sessions) {
            if (!over_budget[s.id]) continue;
            if (state.cooldown.count(s.id) != 0) continue;
            const double budget = effective_budget_gb[s.id];
            const double excess = s.footprint_gb - budget;
            if (excess <= 0.0) continue;
            if (victim == nullptr || excess > best_excess) {
                victim = &s;
                best_excess = excess;
            }
        }
        if (victim != nullptr) {
            add_preview(ActionKind::WouldTerminate, *victim, "largest overage, red band");
            if (in.enforce) {
                add_action(ActionKind::Terminate, *victim, "largest overage, red band");
                state.cooldown[victim->id] = cfg.victim_cooldown_samples + 1;
            }
        }
    }

    return out;
}

}  // namespace pw
