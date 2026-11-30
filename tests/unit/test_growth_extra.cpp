#include "doctest.h"
#include "pw/core/decision.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace {

using Samples = std::vector<std::pair<uint64_t, double>>;

Samples make_readings(double initial_mb, double increase_mb,
                      uint64_t interval_us, uint64_t start_us)
{
    Samples samples;

    for (int i = 0; i < 30; ++i) {
        const auto time =
            start_us + static_cast<uint64_t>(i) * interval_us;

        const double memory =
            (initial_mb + increase_mb * i) / 1024.0;

        samples.emplace_back(time, memory);
    }

    return samples;
}

}

TEST_CASE("growth: higher starting memory keeps the same rate")
{
    pw::Config config;

    const auto first = pw::growth_stats(
        make_readings(128, 4, 1000000, 0), config);

    const auto second = pw::growth_stats(
        make_readings(4096, 4, 1000000, 0), config);

    CHECK(first.mb_per_s == doctest::Approx(4.0));
    CHECK(second.mb_per_s == doctest::Approx(first.mb_per_s));
    CHECK(first.growing);
    CHECK(second.growing);
}

TEST_CASE("growth: shifting timestamps keeps the same rate")
{
    pw::Config config;

    const auto first = pw::growth_stats(
        make_readings(128, 4, 1000000, 0), config);

    const auto second = pw::growth_stats(
        make_readings(128, 4, 1000000, 86400000000ULL), config);

    CHECK(first.mb_per_s == doctest::Approx(4.0));
    CHECK(second.mb_per_s == doctest::Approx(first.mb_per_s));
    CHECK(first.growing);
    CHECK(second.growing);
}

TEST_CASE("growth: doubling the interval halves the rate")
{
    pw::Config config;

    const auto first = pw::growth_stats(
        make_readings(128, 4, 1000000, 0), config);

    const auto second = pw::growth_stats(
        make_readings(128, 4, 2000000, 0), config);

    CHECK(first.mb_per_s == doctest::Approx(4.0));
    CHECK(second.mb_per_s == doctest::Approx(2.0));
    CHECK(second.mb_per_s == doctest::Approx(first.mb_per_s / 2.0));
}

TEST_CASE("growth: uneven sampling uses actual elapsed time")
{
    pw::Config config;
    Samples samples;
    uint64_t seconds = 0;

    for (int i = 0; i < 30; ++i) {
        if (i > 0)
            seconds += (i % 2 == 0) ? 3 : 1;

        const double memory =
            (128.0 + 4.0 * static_cast<double>(seconds)) / 1024.0;

        samples.emplace_back(seconds * 1000000ULL, memory);
    }

    const auto result = pw::growth_stats(samples, config);

    CHECK(result.mb_per_s == doctest::Approx(4.0));
    CHECK(result.positive_fraction == doctest::Approx(1.0));
    CHECK(result.growing);
}
