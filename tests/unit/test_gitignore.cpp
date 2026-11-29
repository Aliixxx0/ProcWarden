#include "doctest.h"

#include <string>
#include <vector>

#include "pw/core/gitignore.hpp"

namespace {

std::vector<std::string> apply(const std::vector<std::string>& lines, bool shared) {
    return pw::apply_gitignore(lines, shared);
}

}  // namespace

TEST_CASE("local storage ignores the whole .procwarden folder") {
    const auto out = apply({"node_modules/"}, false);
    REQUIRE(out.size() == 4);
    CHECK(out[0] == "node_modules/");
    CHECK(out[2] == "# ProcWarden");
    CHECK(out[3] == ".procwarden/");
}

TEST_CASE("shared storage keeps rules but ignores only history") {
    const auto out = apply({"node_modules/"}, true);
    REQUIRE(out.size() == 4);
    CHECK(out[3] == ".procwarden/history/");
}

TEST_CASE("editing gitignore is idempotent") {
    const auto first = apply({"node_modules/"}, false);
    const auto second = apply(first, false);
    const auto third = apply(second, false);
    CHECK(first == second);
    CHECK(second == third);
}

TEST_CASE("switching storage replaces the previous line") {
    const auto local = apply({"node_modules/"}, false);
    const auto shared = apply(local, true);
    CHECK(shared.back() == ".procwarden/history/");
    for (const auto& line : shared) CHECK(line != ".procwarden/");

    const auto back = apply(shared, false);
    CHECK(back.back() == ".procwarden/");
    for (const auto& line : back) CHECK(line != ".procwarden/history/");
}

TEST_CASE("other gitignore entries survive every switch") {
    const auto out = apply({"node_modules/", "dist/", ""}, true);
    CHECK(out[0] == "node_modules/");
    CHECK(out[1] == "dist/");
}
