#include "doctest.h"
#include "pw/config.hpp"
#include "pw/core/registry.hpp"

#include <filesystem>
#include <fstream>
#include <cerrno>
#include <random>

namespace {
struct TempDir {
    std::filesystem::path path;
    TempDir() {
        const auto root = std::filesystem::temp_directory_path();
        std::random_device random;
        for (int attempt = 0; attempt < 100; ++attempt) {
            const auto candidate = root / ("pw-extra-" + std::to_string(random()));
            if (std::filesystem::create_directory(candidate)) {
                path = candidate;
                break;
            }
        }
        REQUIRE_FALSE(path.empty());
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    std::string write(const char* name, const char* body) const {
        const auto file = path / name;
        std::ofstream out(file);
        out << body;
        return file.string();
    }
};
}

TEST_CASE("extra: sampling interval accepts only inclusive limits") {
    pw::Config c;
    c.sample_interval_ms = 99;
    CHECK(c.validate().has_value());
    c.sample_interval_ms = 100;
    CHECK_FALSE(c.validate().has_value());
    c.sample_interval_ms = 60000;
    CHECK_FALSE(c.validate().has_value());
    c.sample_interval_ms = 60001;
    CHECK(c.validate().has_value());
}

TEST_CASE("extra: budget cap rejects zero and values above 100") {
    pw::Config c;
    c.budget_cap_percent = 0;
    CHECK(c.validate().has_value());
    c.budget_cap_percent = 1;
    CHECK_FALSE(c.validate().has_value());
    c.budget_cap_percent = 100;
    CHECK_FALSE(c.validate().has_value());
    c.budget_cap_percent = 101;
    CHECK(c.validate().has_value());
}

TEST_CASE("extra: polling and grace period boundaries") {
    pw::Config c;
    c.poll_ms = 9;
    CHECK(c.validate().has_value());
    c.poll_ms = 10;
    c.grace_ms = 0;
    CHECK_FALSE(c.validate().has_value());
    c.grace_ms = -1;
    CHECK(c.validate().has_value());
}

TEST_CASE("extra: hysteresis sample counts must be positive") {
    pw::Config c;
    c.band_worse_samples = 0;
    CHECK(c.validate().has_value());
    c.band_worse_samples = 1;
    c.band_better_samples = 0;
    CHECK(c.validate().has_value());
    c.band_better_samples = 1;
    CHECK_FALSE(c.validate().has_value());
}

TEST_CASE("extra: swapout hit count cannot exceed its window") {
    pw::Config c;
    c.swapout_window = 3;
    c.swapout_hits = 0;
    CHECK(c.validate().has_value());
    c.swapout_hits = 3;
    CHECK_FALSE(c.validate().has_value());
    c.swapout_hits = 4;
    CHECK(c.validate().has_value());
    c.swapout_window = 0;
    CHECK(c.validate().has_value());
}

TEST_CASE("extra: empty cleanup classes are invalid") {
    pw::Config c;
    c.cleanup_include.clear();
    CHECK(c.validate().has_value());
    c.cleanup_include.push_back("sims");
    CHECK_FALSE(c.validate().has_value());
}

TEST_CASE("extra: malformed config JSON returns EINVAL") {
    TempDir temp;
    auto result = pw::Config::load_files(temp.write("config.json", "{"), "");
    REQUIRE_FALSE(result.ok());
    CHECK(result.error().code == EINVAL);
}

TEST_CASE("extra: config JSON must have an object at the top level") {
    TempDir temp;
    auto result = pw::Config::load_files("", temp.write("settings.json", "[]"));
    REQUIRE_FALSE(result.ok());
    CHECK(result.error().code == EINVAL);
}

TEST_CASE("extra: malformed registry JSON returns EINVAL") {
    TempDir temp;
    auto result = pw::Registry::load(temp.write("registry.json", "{"));
    REQUIRE_FALSE(result.ok());
    CHECK(result.error().code == EINVAL);
}

TEST_CASE("extra: registry preserves two sessions and owner identity") {
    TempDir temp;
    const auto file = (temp.path / "registry.json").string();
    pw::Registry registry;
    pw::RegistryEntry first;
    first.sess_id = 1;
    first.owner_pid = 123;
    first.owner_start_sec = 77;
    first.owner_start_usec = 88;
    first.name = "first";
    first.pausable = true;
    auto second = first;
    second.sess_id = 2;
    second.name = "second";
    second.pausable = false;
    registry.entries = {first, second};
    REQUIRE_FALSE(registry.save(file).has_value());
    auto result = pw::Registry::load(file);
    REQUIRE(result.ok());
    const auto& entries = result.value().entries;
    REQUIRE(entries.size() == 2);
    CHECK(entries[0].sess_id == 1);
    CHECK(entries[0].owner_pid == 123);
    CHECK(entries[0].owner_start_sec == 77);
    CHECK(entries[0].owner_start_usec == 88);
    CHECK(entries[0].pausable);
    CHECK(entries[1].sess_id == 2);
    CHECK(entries[1].name == "second");
    CHECK_FALSE(entries[1].pausable);
    CHECK_FALSE(std::filesystem::exists(file + ".tmp"));
}
