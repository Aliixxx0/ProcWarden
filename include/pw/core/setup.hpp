#pragma once

#include <string>
#include <vector>

namespace pw {

// First-run setup: the "every session vs specific agents" choice.
//
// Pure string builders live here so the unit tests can assert the exact text
// that ends up in the shell rc / the agent config file; the filesystem and the
// interactive prompt live in src/cli/cmd_setup.cpp.

// The agents ProcWarden knows how to wrap / write instructions for.
std::vector<std::string> default_agents();

// The pip command that installs graphify (update=false) or updates an existing
// copy in place (update=true). "Installed -> just update" maps to --upgrade.
std::string graphify_pip_command(bool update);

// The config file the agent reads its project/global instructions from:
// "CLAUDE.md" for claude, "AGENTS.md" for codex/opencode, "" if unknown.
std::string agent_config_file(const std::string& agent);

// The instruction block pasted into the agent's config: tells the model to run
// long-running work through `procwarden run -- ...`, with a Windows/WSL note.
std::string agent_snippet(const std::string& agent);

// The contents of ~/.procwarden/wrap.sh: shell functions that launch each agent
// through `procwarden run`, falling back to the bare binary when the warden is
// not installed. Cross-shell (zsh + bash), idempotent to regenerate.
std::string wrap_script(const std::vector<std::string>& agents);

// The one line to source into a shell rc so the wrapper takes effect.
std::string shell_source_line();

// Append `line` to `lines` unless it is already there (idempotent re-run).
std::vector<std::string> append_line_if_missing(const std::vector<std::string>& lines,
                                                const std::string& line);

}  // namespace pw
