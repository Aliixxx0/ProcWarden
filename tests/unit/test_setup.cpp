#include "doctest.h"

#include <string>
#include <vector>

#include "pw/core/setup.hpp"

TEST_CASE("default agents are claude, codex and opencode") {
    const auto a = pw::default_agents();
    REQUIRE(a.size() == 3);
    CHECK(a[0] == "claude");
    CHECK(a[1] == "codex");
    CHECK(a[2] == "opencode");
}

TEST_CASE("graphify pip command installs vs updates in place") {
    CHECK(pw::graphify_pip_command(false) == "python3 -m pip install graphify");
    const std::string update = pw::graphify_pip_command(true);
    CHECK(update.find("--upgrade") != std::string::npos);
    CHECK(update.find("install") != std::string::npos);
    CHECK(update.find("graphify") != std::string::npos);
    // It is an update, not a fresh install.
    CHECK(update != pw::graphify_pip_command(false));
}

TEST_CASE("agent_config_file maps to the right instruction file") {
    CHECK(pw::agent_config_file("claude") == "CLAUDE.md");
    CHECK(pw::agent_config_file("codex") == "AGENTS.md");
    CHECK(pw::agent_config_file("opencode") == "AGENTS.md");
    CHECK(pw::agent_config_file("unknown") == "");
}

TEST_CASE("the agent snippet tells the model to use procwarden run and notes Windows") {
    const std::string s = pw::agent_snippet("claude");
    CHECK(s.find("# ProcWarden (memory warden)") != std::string::npos);
    CHECK(s.find("procwarden run --") != std::string::npos);
    CHECK(s.find("procwarden run --phase") != std::string::npos);
    CHECK(s.find("procwarden watch") != std::string::npos);
    // The platform note is honest: macOS tool, no native Windows build.
    CHECK(s.find("macOS tool") != std::string::npos);
    CHECK(s.find("WSL") != std::string::npos);
    CHECK(s.find("no native Windows build") != std::string::npos);
}

TEST_CASE("wrap_script launches each agent through procwarden run") {
    const std::string s = pw::wrap_script({"claude", "codex"});
    CHECK(s.find("_procwarden_wrap()") != std::string::npos);
    CHECK(s.find("exec procwarden run -- \"$@\"") != std::string::npos);
    // Real path captured before the function shadows the name (cross-shell).
    CHECK(s.find("_PW_PATH_claude=\"$(command -v claude 2>/dev/null)\"") != std::string::npos);
    CHECK(s.find("_PW_PATH_codex=\"$(command -v codex 2>/dev/null)\"") != std::string::npos);
    CHECK(s.find("claude() {") != std::string::npos);
    CHECK(s.find("codex() {") != std::string::npos);
    CHECK(s.find("procwarden: claude not found") != std::string::npos);
}

TEST_CASE("wrap_script skips empty agent names") {
    const std::string s = pw::wrap_script({"claude", ""});
    CHECK(s.find("claude() {") != std::string::npos);
    CHECK(s.find("_PW_PATH_claude=") != std::string::npos);
    // The blank name emits no empty-named variable or function.
    CHECK(s.find("_PW_PATH_=\"") == std::string::npos);
    CHECK(s.find("\n() {") == std::string::npos);
}

TEST_CASE("shell_source_line is a single guarded source line") {
    CHECK(pw::shell_source_line() ==
          "[ -f ~/.procwarden/wrap.sh ] && . ~/.procwarden/wrap.sh");
}

TEST_CASE("append_line_if_missing is idempotent") {
    const std::vector<std::string> lines{"# one", "echo hi"};
    const std::string line = "[ -f ~/.procwarden/wrap.sh ] && . ~/.procwarden/wrap.sh";
    const auto once = pw::append_line_if_missing(lines, line);
    CHECK(once.size() == 3);
    CHECK(once.back() == line);
    const auto twice = pw::append_line_if_missing(once, line);
    CHECK(twice.size() == 3);  // no duplicate
}
