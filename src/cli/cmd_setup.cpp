#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "cli.hpp"
#include "theme.hpp"
#include "pw/core/setup.hpp"
#include "pw/config.hpp"

namespace pw {
namespace {

std::string read_file(const std::string& path) {
    std::ifstream in(path);
    if (!in) return std::string();
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool write_file(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;
    out << content;
    return out.good();
}

std::vector<std::string> split_agents(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ',') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

int setup_usage() {
    std::fprintf(stderr,
                 "usage: procwarden setup [--mode every|specific] [--agents a,b,c]\n"
                 "                          [--write] [--show]\n"
                 "  --mode every      auto-wrap agent commands through procwarden run\n"
                 "  --mode specific   print instructions to paste into each agent's config\n"
                 "  --agents a,b,c    which agents (default: claude,codex,opencode)\n"
                 "  --write           also write the snippets to the project config files\n"
                 "  --show            print the stored choice and exit\n");
    return 2;
}

// Appends `line` to <file> unless already present; creates the file if missing.
bool append_source_line(const std::string& rc_path, const std::string& line) {
    const std::string existing = read_file(rc_path);
    std::vector<std::string> lines;
    std::istringstream in(existing);
    std::string l;
    while (std::getline(in, l)) lines.push_back(l);
    if (existing.empty() || existing.back() == '\n') {
        // keep as-is; append_line_if_missing works on the raw lines
    }
    const std::vector<std::string> next = append_line_if_missing(lines, line);
    std::string out;
    for (const auto& e : next) out += e + "\n";
    return write_file(rc_path, out);
}

// Idempotently appends `snippet` to `path` unless the ProcWarden block is
// already there. Returns false only when the write fails.
bool append_snippet(const std::string& path, const std::string& snippet) {
    const std::string existing = read_file(path);
    if (existing.find("# ProcWarden (memory warden)") != std::string::npos) return true;
    std::string out = existing;
    if (!out.empty() && out.back() != '\n') out += "\n";
    out += snippet;
    return write_file(path, out);
}

std::string setup_json_path() { return procwarden_home() + "/setup.json"; }

void write_setup_record(const std::string& mode, const std::vector<std::string>& agents) {
    std::error_code ec;
    std::filesystem::create_directories(procwarden_home(), ec);
    nlohmann::json j;
    j["version"] = 1;
    j["mode"] = mode;
    j["agents"] = agents;
    std::ofstream out(setup_json_path(), std::ios::trunc);
    if (out) out << j.dump(2) << "\n";
}

}  // namespace

int cmd_setup(const std::vector<std::string>& args) {
    namespace fs = std::filesystem;

    std::string mode;
    std::vector<std::string> agents = default_agents();
    bool write_snippets = false;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--mode" && i + 1 < args.size()) {
            mode = args[++i];
        } else if (a == "--agents" && i + 1 < args.size()) {
            agents = split_agents(args[++i]);
        } else if (a == "--write") {
            write_snippets = true;
        } else if (a == "--show") {
            const std::string record = read_file(setup_json_path());
            if (record.empty()) {
                std::printf("ProcWarden setup: not configured yet\n");
            } else {
                std::printf("%s", record.c_str());
            }
            return 0;
        } else {
            std::fprintf(stderr, "procwarden setup: unknown option %s\n", a.c_str());
            return setup_usage();
        }
    }

    // Mode: explicit flag, or an interactive prompt, or refuse (scripts/CI).
    if (mode.empty()) {
        if (isatty(STDIN_FILENO) != 1) return setup_usage();
        std::printf("Run ProcWarden on every session, or only specific agents?\n"
                    "  every     auto-wrap agent commands (%s) through `procwarden run`\n"
                    "  specific  print instructions to paste into each agent's config\n"
                    "[every/specific] ",
                    "claude/codex/opencode");
        std::fflush(stdout);
        std::string line;
        for (int tries = 0; tries < 3 && mode.empty(); ++tries) {
            if (!std::getline(std::cin, line)) break;
            if (!line.empty() && (line[0] == 'e' || line[0] == 'E')) mode = "every";
            else if (!line.empty() && (line[0] == 's' || line[0] == 'S')) mode = "specific";
            else {
                std::printf("[every/specific] ");
                std::fflush(stdout);
            }
        }
        if (mode.empty()) {
            std::fprintf(stderr, "procwarden setup: need 'every' or 'specific'\n");
            return 2;
        }
    }
    if (mode != "every" && mode != "specific") {
        std::fprintf(stderr, "procwarden setup: --mode must be 'every' or 'specific'\n");
        return 2;
    }

    if (agents.empty()) agents = default_agents();

    if (mode == "every") {
        std::error_code ec;
        fs::create_directories(procwarden_home(), ec);
        const std::string wrap_path = procwarden_home() + "/wrap.sh";
        if (!write_file(wrap_path, wrap_script(agents))) {
            std::fprintf(stderr, "procwarden setup: cannot write %s\n", wrap_path.c_str());
            return 1;
        }
        std::printf("auto-wrap on (every session)\n");
        std::printf("  wrote %s\n", wrap_path.c_str());

        const std::string line = shell_source_line();
        for (const std::string& rc : {".zshrc", ".bashrc"}) {
            const std::string rc_path = fs::path(home_dir()) / rc;
            if (!append_source_line(rc_path, line)) {
                std::fprintf(stderr, "procwarden setup: cannot write %s\n", rc_path.c_str());
                return 1;
            }
            std::printf("  sourced from %s\n", rc_path.c_str());
        }
        std::printf("next: open a new shell, or run `. ~/.procwarden/wrap.sh`\n");
    } else {
        std::printf("specific agents (instructions for the AI model)\n");
        for (const std::string& agent : agents) {
            const std::string file = agent_config_file(agent);
            const fs::path project_file = fs::current_path() / file;
            std::printf("\n--- %s -> %s (%s) ---\n", agent.c_str(), file.c_str(),
                        project_file.c_str());
            std::printf("%s", agent_snippet(agent).c_str());
            if (write_snippets && !file.empty()) {
                const bool ok = append_snippet(project_file.string(), agent_snippet(agent));
                std::printf("  [%s] wrote %s\n", ok ? "x" : " ",
                            project_file.c_str());
            }
        }
        if (!write_snippets)
            std::printf("\n(re-run with --write to write these into the project files)\n");
        std::printf("\nnext: run `procwarden run -- <your-agent>` to track a session\n");
    }

    write_setup_record(mode, agents);
    return 0;
}

}  // namespace pw
