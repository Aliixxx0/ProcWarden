#include "doctest.h"

#include <filesystem>
#include <fstream>

#include "pw/config.hpp"

namespace {

std::string write_temp(const std::string& name, const std::string& body) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream out(path);
    out << body;
    return path.string();
}

}  // namespace

TEST_CASE("config defaults match the brief") {
    const pw::Config c = pw::Config::defaults();
    CHECK(c.storage == pw::Storage::Local);
    CHECK(c.watch_opencode);
    CHECK(c.watch_sims);
    CHECK(c.watch_dev_servers);
    CHECK_FALSE(c.watch_package_caches);
    CHECK(c.normal_mode == pw::NormalMode::Auto);
    CHECK(c.low_gb == doctest::Approx(5.0));
    CHECK(c.high_gb == doctest::Approx(9.0));
    CHECK(c.cleanup_always_ask);
    CHECK_FALSE(c.enforce);
    CHECK(c.cleanup_include.size() == 7);
    CHECK(c.grace_ms == 5000);
    CHECK(c.budget_cap_percent == 25);
}

TEST_CASE("config precedence: defaults < home < project") {
    const std::string home = write_temp("pw_home_cfg.json",
        R"({"sample_interval_ms":2000,"enforce":true,"storage":"shared"})");
    const std::string proj = write_temp("pw_proj_cfg.json",
        R"({"watch":{"opencode":false},"normal_range":{"low_gb":6,"high_gb":10},
            "cleanup":{"include":["sims","npm"]}})");

    auto r = pw::Config::load_files(home, proj);
    REQUIRE(r.ok());
    const pw::Config& c = r.value();
    CHECK(c.sample_interval_ms == 2000);   // home
    CHECK(c.enforce);                      // home
    CHECK(c.storage == pw::Storage::Shared);
    CHECK_FALSE(c.watch_opencode);         // project wins
    CHECK(c.low_gb == doctest::Approx(6.0));
    CHECK(c.high_gb == doctest::Approx(10.0));
    REQUIRE(c.cleanup_include.size() == 2);
    CHECK(c.cleanup_include[0] == "sims");
}

TEST_CASE("always_ask=false is rejected") {
    pw::Config c;
    nlohmann::json j = nlohmann::json::parse(R"({"cleanup":{"always_ask":false}})");
    c.apply_json(j);
    auto e = c.validate();
    REQUIRE(e.has_value());
    CHECK(e->code == EINVAL);
}

TEST_CASE("invalid normal range is rejected") {
    pw::Config c;
    c.low_gb = 9.0;
    c.high_gb = 5.0;
    auto e = c.validate();
    REQUIRE(e.has_value());
}

TEST_CASE("settings JSON round trip") {
    pw::Config a;
    a.storage = pw::Storage::Shared;
    a.enforce = true;
    a.low_gb = 7.0;
    a.high_gb = 11.5;
    a.alerts = pw::Alerts::Proactive;
    a.sample_interval_ms = 750;

    const nlohmann::json j = a.to_json();
    pw::Config b;
    b.apply_json(j);

    CHECK(b.storage == pw::Storage::Shared);
    CHECK(b.enforce);
    CHECK(b.low_gb == doctest::Approx(7.0));
    CHECK(b.high_gb == doctest::Approx(11.5));
    CHECK(b.alerts == pw::Alerts::Proactive);
    CHECK(b.sample_interval_ms == 750);
    CHECK(b.cleanup_include == a.cleanup_include);
}

TEST_CASE("missing config files fall back to defaults") {
    auto r = pw::Config::load_files("", "");
    REQUIRE(r.ok());
    CHECK(r.value().sample_interval_ms == 1000);
}

TEST_CASE("`set` keys round trip: ram capacity, agents, error verbosity") {
    // Defaults: detect the RAM, four sessions, normal verbosity.
    const pw::Config d = pw::Config::defaults();
    CHECK(d.ram_capacity_gb == 0.0);
    CHECK(d.max_active_sessions == 4);
    CHECK(d.errors == pw::ErrorLevel::Normal);
    CHECK(std::string(pw::error_level_name(pw::ErrorLevel::Quiet)) == "quiet");
    CHECK(std::string(pw::error_level_name(pw::ErrorLevel::Verbose)) == "verbose");

    // What `procwarden set` writes is what the config reads back.
    pw::Config c;
    c.apply_json(nlohmann::json::parse(
        R"({"ram_gb":8.0,"max_active_sessions":3,"errors":"verbose"})"));
    CHECK(c.ram_capacity_gb == doctest::Approx(8.0));
    CHECK(c.max_active_sessions == 3);
    CHECK(c.errors == pw::ErrorLevel::Verbose);
    CHECK_FALSE(c.validate().has_value());

    // ...and survives a write/read cycle (settings --json, init --force).
    const nlohmann::json out = c.to_json();
    CHECK(out.value("ram_gb", 0.0) == doctest::Approx(8.0));
    CHECK(out.value("errors", std::string()) == "verbose");
    CHECK(out.value("max_active_sessions", 0) == 3);

    // Out-of-range values are refused before they reach the file.
    for (const char* bad : {R"({"ram_gb":0.5})", R"({"ram_gb":4096})",
                            R"({"max_active_sessions":0})",
                            R"({"max_active_sessions":65})"}) {
        pw::Config wrong;
        wrong.apply_json(nlohmann::json::parse(bad));
        auto e = wrong.validate();
        REQUIRE_MESSAGE(e.has_value(), bad);
        CHECK(e->code == EINVAL);
    }
}

TEST_CASE("notify is off by default, round trips, and cannot break validation") {
    CHECK_FALSE(pw::Config::defaults().notify);

    pw::Config c;
    c.apply_json(nlohmann::json::parse(R"({"notify":true})"));
    CHECK(c.notify);
    CHECK(c.to_json().value("notify", false));
    CHECK_FALSE(c.validate().has_value());  // a bool never invalidates a config

    pw::Config off;
    off.apply_json(nlohmann::json::parse(R"({"notify":false})"));
    CHECK_FALSE(off.notify);
    CHECK_FALSE(off.to_json().value("notify", true));
}
