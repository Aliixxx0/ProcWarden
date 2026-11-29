#include "doctest.h"

#include <cstdint>
#include <vector>

#include "pw/core/decision.hpp"

namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;

pw::DecisionInput input(double total_gb, double used_gb, uint32_t pressure = 1) {
    pw::DecisionInput in;
    in.total = static_cast<uint64_t>(total_gb * kGiB);
    in.used = static_cast<uint64_t>(used_gb * kGiB);
    in.pressure_level = pressure;
    return in;
}

pw::SessionLoad load(int id, double footprint, double usual, bool idle) {
    pw::SessionLoad s;
    s.id = id;
    s.label = "sess-" + std::to_string(id);
    s.footprint_gb = footprint;
    s.usual_gb = usual;
    s.idle = idle;
    s.pausable = false;
    return s;
}

}  // namespace

TEST_CASE("band boundaries follow the 40/20/10 table") {
    CHECK(pw::band_from_available(60.0) == pw::Band::Green);
    CHECK(pw::band_from_available(40.0) == pw::Band::Green);
    CHECK(pw::band_from_available(39.9) == pw::Band::Yellow);
    CHECK(pw::band_from_available(20.0) == pw::Band::Yellow);
    CHECK(pw::band_from_available(19.9) == pw::Band::Orange);
    CHECK(pw::band_from_available(10.0) == pw::Band::Orange);
    CHECK(pw::band_from_available(9.9) == pw::Band::Red);
}

TEST_CASE("kernel pressure warning bumps to orange, critical forces red") {
    pw::Config cfg;
    pw::DecisionState state;

    // 30% available is YELLOW; warning pressure makes it ORANGE.
    for (int i = 0; i < 2 * cfg.band_worse_samples; ++i)
        pw::decide(state, input(16, 11.2, 2), cfg);
    CHECK(state.band == pw::Band::Orange);

    pw::DecisionState critical;
    const auto d = pw::decide(critical, input(16, 8, 4), cfg);
    CHECK(d.band == pw::Band::Red);
    CHECK(d.reason.find("critical") != std::string::npos);
}

TEST_CASE("swap-outs escalate to at least yellow") {
    pw::Config cfg;
    pw::DecisionState state;
    state.band = pw::Band::Green;
    for (int i = 0; i < 4; ++i) state.swapouts.push_back(true);

    for (int i = 0; i < cfg.band_worse_samples; ++i) {
        auto in = input(16, 8, 1);  // 50% available -> green candidate
        in.swapout_this_sample = true;
        pw::decide(state, in, cfg);
    }
    CHECK(state.band == pw::Band::Yellow);
}

TEST_CASE("hysteresis needs 3 worse and 10 better samples") {
    pw::Config cfg;
    pw::DecisionState state;

    // 30% available -> YELLOW candidate, but stay GREEN for two samples.
    CHECK(pw::decide(state, input(16, 11.2), cfg).band == pw::Band::Green);
    CHECK(pw::decide(state, input(16, 11.2), cfg).band == pw::Band::Green);
    CHECK(pw::decide(state, input(16, 11.2), cfg).band == pw::Band::Yellow);

    // Recovery needs 40 + 5 points; use 46%.
    for (int i = 0; i < cfg.band_better_samples - 1; ++i)
        CHECK(pw::decide(state, input(16, 8.64), cfg).band == pw::Band::Yellow);
    CHECK(pw::decide(state, input(16, 8.64), cfg).band == pw::Band::Green);
}

TEST_CASE("recovery needs the 5-point margin") {
    pw::Config cfg;
    pw::DecisionState state;
    state.band = pw::Band::Yellow;

    // 42% is above the 40% boundary but below 45%.
    for (int i = 0; i < 20; ++i)
        CHECK(pw::decide(state, input(16, 9.28), cfg).band == pw::Band::Yellow);

    // 46% clears the margin; 10 samples recover.
    for (int i = 0; i < cfg.band_better_samples - 1; ++i)
        CHECK(pw::decide(state, input(16, 8.64), cfg).band == pw::Band::Yellow);
    CHECK(pw::decide(state, input(16, 8.64), cfg).band == pw::Band::Green);
}

TEST_CASE("observe mode previews, enforce mode terminates the over-budget session") {
    pw::Config cfg;
    pw::DecisionState state;
    state.band = pw::Band::Red;

    pw::SessionLoad s = load(2, 6.0, 3.0, false);
    s.budget_bytes = static_cast<uint64_t>(1.0 * kGiB);
    s.pausable = false;

    pw::DecisionInput in = input(16, 15, 2);  // red + warning pressure
    in.sessions.push_back(s);

    // Budget needs three consecutive samples.
    auto d = pw::decide(state, in, cfg);
    CHECK(d.actions.empty());
    d = pw::decide(state, in, cfg);
    CHECK(d.actions.empty());
    d = pw::decide(state, in, cfg);
    REQUIRE(d.would.size() == 1);
    CHECK(d.would[0].kind == pw::ActionKind::WouldTerminate);
    CHECK(d.actions.empty());

    in.enforce = true;
    d = pw::decide(state, in, cfg);
    REQUIRE(d.actions.size() == 1);
    CHECK(d.actions[0].kind == pw::ActionKind::Terminate);
    CHECK(d.actions[0].sess_id == 2);

    // Per-victim cooldown: no repeat for five samples.
    for (int i = 0; i < cfg.victim_cooldown_samples; ++i) {
        d = pw::decide(state, in, cfg);
        CHECK(d.actions.empty());
    }
}

TEST_CASE("orange pauses only pausable growing sessions") {
    pw::Config cfg;
    pw::DecisionState state;
    state.band = pw::Band::Orange;

    pw::SessionLoad grower = load(3, 6.0, 2.0, false);
    grower.pausable = true;
    grower.growing = true;

    pw::SessionLoad quiet = load(4, 6.0, 2.0, false);
    quiet.pausable = true;
    quiet.growing = false;

    pw::DecisionInput in = input(16, 14);  // 12.5% -> orange
    in.enforce = true;
    in.sessions = {grower, quiet};

    const auto d = pw::decide(state, in, cfg);
    REQUIRE(d.actions.size() == 1);
    CHECK(d.actions[0].kind == pw::ActionKind::Pause);
    CHECK(d.actions[0].sess_id == 3);
}

TEST_CASE("no automatic kill without a budget") {
    pw::Config cfg;
    pw::DecisionState state;
    state.band = pw::Band::Red;

    pw::DecisionInput in = input(16, 15, 2);
    in.enforce = true;
    in.sessions.push_back(load(5, 8.0, 4.0, true));

    const auto d = pw::decide(state, in, cfg);
    CHECK(d.actions.empty());
}

TEST_CASE("abandoned sessions are suggested in every band") {
    pw::Config cfg;
    pw::DecisionState state;
    state.band = pw::Band::Green;

    pw::SessionLoad s = load(6, 1.0, 1.0, false);
    s.owner_alive = false;

    pw::DecisionInput in = input(16, 8);
    in.enforce = true;
    in.sessions.push_back(s);

    const auto d = pw::decide(state, in, cfg);
    REQUIRE(d.would.size() == 1);
    CHECK(d.would[0].kind == pw::ActionKind::WouldTerminate);
    CHECK(d.actions.empty());
}

TEST_CASE("budget is capped at 25 percent of RAM") {
    pw::Config cfg;
    pw::DecisionState state;
    state.band = pw::Band::Red;

    pw::SessionLoad s = load(7, 5.0, 0.0, false);
    s.budget_bytes = static_cast<uint64_t>(8.0 * kGiB);  // capped to 4 GiB

    pw::DecisionInput in = input(16, 15, 2);
    in.enforce = true;
    in.sessions.push_back(s);

    // 5 GiB > 4 GiB effective budget, three samples -> terminate.
    pw::decide(state, in, cfg);
    pw::decide(state, in, cfg);
    const auto d = pw::decide(state, in, cfg);
    REQUIRE(d.actions.size() == 1);
    CHECK(d.actions[0].kind == pw::ActionKind::Terminate);
}

TEST_CASE("growth rule needs slope, rise and a positive trend") {
    pw::Config cfg;
    std::vector<std::pair<uint64_t, double>> points;
    for (int i = 0; i < 6; ++i)
        points.emplace_back(static_cast<uint64_t>(i) * 1'000'000ull, 1.0 + 0.1 * i);

    const auto g = pw::growth_stats(points, cfg);
    CHECK(g.mb_per_s > cfg.growth_mb_s);
    CHECK(g.rise_mb >= cfg.growth_rise_mb);
    CHECK(g.positive_fraction == doctest::Approx(1.0));
    CHECK(g.growing);

    std::vector<std::pair<uint64_t, double>> flat;
    for (int i = 0; i < 6; ++i)
        flat.emplace_back(static_cast<uint64_t>(i) * 1'000'000ull, 2.0);
    CHECK_FALSE(pw::growth_stats(flat, cfg).growing);
}
