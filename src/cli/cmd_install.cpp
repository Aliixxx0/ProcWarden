#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "cli.hpp"
#include "theme.hpp"
#include "pw/config.hpp"

namespace pw {
namespace {

std::string which(const std::string& name) {
    const std::string cmd = "command -v " + name + " 2>/dev/null";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (pipe == nullptr) return std::string();
    char buf[1024] = {};
    std::string out;
    if (std::fgets(buf, sizeof(buf), pipe) != nullptr) out = buf;
    pclose(pipe);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
        out.pop_back();
    return out;
}

std::string xml_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '&') {
            out += '&';
            out += "amp;";
        } else if (c == '<') {
            out += '&';
            out += "lt;";
        } else if (c == '>') {
            out += '&';
            out += "gt;";
        } else {
            out += c;
        }
    }
    return out;
}

// The extension is optional: a shell script that reads `watch --json` can act
// as a stand-in panel.
bool have_extension(const std::string& self_dir, std::string& vsix) {
    for (const std::string& candidate :
         {self_dir + "/procwarden.vsix", std::string("./procwarden.vsix")}) {
        if (std::filesystem::exists(candidate)) {
            vsix = std::filesystem::path(candidate).string();
            return true;
        }
    }
    return false;
}

std::string daemon_path(const std::string& self_path) {
    namespace fs = std::filesystem;
    std::string self = self_path;
    if (self.find('/') == std::string::npos) self = which(self_path);
    fs::path daemon;
    if (!self.empty()) daemon = fs::path(self).parent_path() / "procwardend";
    if (daemon.empty() || !fs::exists(daemon)) {
        const std::string found = which("procwardend");
        if (!found.empty()) daemon = found;
    }
    return daemon.empty() ? std::string() : daemon.string();
}

// ProcWarden's IDE panel is layered on graphify: it shows the project's graph
// and module report next to the memory panel. The library therefore has to be
// installed before ours, and we say so instead of installing half a system.
struct GraphifyState {
    bool library = false;   // the `graphify` command is on PATH
    bool graph = false;     // this project already has graphify-out/
    std::string path;       // graphify-out/GRAPH_REPORT.md
};

GraphifyState graphify_state() {
    GraphifyState g;
    g.library = !which("graphify").empty();
    const std::filesystem::path report =
        std::filesystem::current_path() / "graphify-out" / "GRAPH_REPORT.md";
    g.path = report.string();
    g.graph = std::filesystem::exists(report);
    return g;
}

int require_graphify() {
    const GraphifyState g = graphify_state();
    if (g.library) return 0;

    std::fprintf(stderr,
                 "%sprocwarden install: graphify must be installed first%s\n"
                 "  graphify library   %sNOT FOUND%s (`graphify` is not on PATH)\n"
                 "  graphify-out/      %s\n"
                 "\n"
                 "ProcWarden reads graphify's report for the project name and module count\n"
                 "and links graphify-out/ into the panel, so it will not install itself on a\n"
                 "machine without it. Fix, then run install again:\n"
                 "    python3 -m pip install graphify\n"
                 "    graphify update .          # build this project's graph\n",
                 theme::bad(), theme::reset(), theme::bad(), theme::reset(),
                 g.graph ? g.path.c_str() : "missing (no graph for this project yet)");
    return 1;
}

}  // namespace

int cmd_install(const std::vector<std::string>& args, const std::string& self_path) {
    namespace fs = std::filesystem;

    bool no_start = false;
    bool no_init = false;
    for (const auto& arg : args) {
        if (arg == "--no-start")
            no_start = true;
        else if (arg == "--no-init")
            no_init = true;
        else {
            std::fprintf(stderr, "procwarden install: unknown option %s\n", arg.c_str());
            return 2;
        }
    }

    // Hard prerequisite: the panel is built on graphify's report.
    if (const int rc = require_graphify(); rc != 0) return rc;

    const std::string daemon = daemon_path(self_path);
    if (daemon.empty()) {
        std::fprintf(stderr,
                     "procwarden install: cannot find procwardend next to procwarden\n"
                     "build first: cmake --build --preset release\n");
        return 1;
    }

    const std::string home = procwarden_home();
    std::error_code ec;
    fs::create_directories(home, ec);
    const fs::path agents = fs::path(home_dir()) / "Library" / "LaunchAgents";
    fs::create_directories(agents, ec);
    if (ec) {
        std::fprintf(stderr, "procwarden install: %s\n", ec.message().c_str());
        return 1;
    }

    // 1. Editors: the panel is installed first so the user can see it.
    nlohmann::json editors;
    for (const char* name : {"code", "cursor"}) {
        const std::string found = which(name);
        if (!found.empty()) editors[name] = found;
    }
    std::string vsix;
    const bool have_vsix =
        have_extension(fs::path(self_path).parent_path().string(), vsix);
    bool panel_installed = false;
    if (have_vsix && !editors.empty()) {
        for (auto it = editors.begin(); it != editors.end(); ++it) {
            const std::string cmd =
                "'" + it.key() + "' --install-extension '" + vsix + "' >/dev/null 2>&1";
            if (std::system(cmd.c_str()) == 0) panel_installed = true;
        }
    }

    // 2. The launchd user agent.
    const fs::path plist = agents / "com.procwarden.daemon.plist";
    const std::string log_path = home + "/warden.log";
    const std::string out_path = home + "/daemon.out";
    const std::string err_path = home + "/daemon.err";

    std::string xml;
    xml += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    xml += "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
           "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n";
    xml += "<plist version=\"1.0\"><dict>\n";
    xml += "  <key>Label</key><string>com.procwarden.daemon</string>\n";
    xml += "  <key>ProgramArguments</key><array>\n";
    xml += "    <string>" + xml_escape(daemon) + "</string>\n";
    xml += "    <string>--log</string>\n";
    xml += "    <string>" + xml_escape(log_path) + "</string>\n";
    xml += "  </array>\n";
    xml += "  <key>RunAtLoad</key><true/>\n";
    xml += "  <key>KeepAlive</key><true/>\n";
    xml += "  <key>StandardOutPath</key><string>" + xml_escape(out_path) + "</string>\n";
    xml += "  <key>StandardErrorPath</key><string>" + xml_escape(err_path) + "</string>\n";
    xml += "</dict></plist>\n";

    {
        std::ofstream out(plist, std::ios::trunc);
        if (!out) {
            std::fprintf(stderr, "procwarden install: cannot write %s\n", plist.c_str());
            return 1;
        }
        out << xml;
    }
    chmod(plist.c_str(), 0644);

    bool agent_loaded = false;
    if (!no_start) {
        const std::string uid = std::to_string(getuid());
        const std::string bootstrap = "launchctl bootstrap gui/" + uid + " '" + plist.string() +
                                      "' 2>/dev/null";
        agent_loaded = std::system(bootstrap.c_str()) == 0;
        if (!agent_loaded) {
            const std::string load =
                "launchctl load -w '" + plist.string() + "' 2>/dev/null";
            agent_loaded = std::system(load.c_str()) == 0;
            if (!agent_loaded)
                std::fprintf(stderr,
                             "procwarden install: launchctl failed; load manually with:\n"
                             "  launchctl bootstrap gui/%s '%s'\n",
                             uid.c_str(), plist.c_str());
        }
    }

    // 3. Project folder.
    bool inited = false;
    if (!no_init) {
        const int rc = cmd_init({"--project", fs::current_path().string()});
        inited = rc == 0;
    }

    nlohmann::json record;
    record["daemon"] = daemon;
    record["plist"] = plist.string();
    record["editors"] = editors;
    record["vsix"] = vsix;
    {
        std::ofstream out(home + "/install.json", std::ios::trunc);
        if (out) out << record.dump(2) << "\n";
    }

    // 4. Checklist (spec Phase 12).
    const GraphifyState g = graphify_state();
    const bool graph_report = g.graph;
    std::printf("checklist:\n");
    std::printf("  [x] graphify library: found on PATH (prerequisite)\n");
    std::printf("  [%s] project graph: %s\n", graph_report ? "x" : " ",
                graph_report ? g.path.c_str() : "missing - run `graphify update .`");
    std::printf("  [%s] IDEs found: %s\n", editors.empty() ? " " : "x",
                editors.empty() ? "none (code/cursor CLI not on PATH)" : editors.dump().c_str());
    if (!have_vsix) {
        std::printf("  [-] panel: procwarden.vsix not present (skip)\n");
    } else {
        std::printf("  [%s] panel installed (%s)\n", panel_installed ? "x" : " ",
                    vsix.c_str());
    }
    std::printf("  [%s] LaunchAgent: %s%s\n", no_start ? " " : (agent_loaded ? "x" : " "),
                plist.c_str(), no_start ? " (not loaded)" : "");
    std::printf("  [%s] .procwarden/ created\n", inited ? "x" : " ");
    std::printf("  [%s] graphify-out/ linked (read-only)\n", graph_report ? "x" : " ");
    std::printf("next: procwarden run -- your-agent ...\n");
    return 0;
}

int cmd_uninstall(const std::vector<std::string>& args, const std::string& self_path) {
    namespace fs = std::filesystem;

    bool purge = false;
    for (const auto& arg : args) {
        if (arg == "--purge")
            purge = true;
        else {
            std::fprintf(stderr, "procwarden uninstall: unknown option %s\n", arg.c_str());
            return 2;
        }
    }

    const fs::path agents =
        fs::path(home_dir()) / "Library" / "LaunchAgents" / "com.procwarden.daemon.plist";

    const std::string uid = std::to_string(getuid());
    const std::string bootout = "launchctl bootout gui/" + uid + " '" + agents.string() +
                                 "' 2>/dev/null";
    if (std::system(bootout.c_str()) != 0) {
        const std::string unload =
            "launchctl unload -w '" + agents.string() + "' 2>/dev/null";
        std::system(unload.c_str());
    }
    std::error_code ec;
    const bool plist_removed = fs::exists(agents) && fs::remove(agents, ec);
    fs::remove(procwarden_home() + "/install.json", ec);

    // The optional panel is removed when the package is present.
    std::string vsix;
    if (have_extension(fs::path(self_path).parent_path().string(), vsix)) {
        for (const char* name : {"code", "cursor"}) {
            if (which(name).empty()) continue;
            const std::string cmd = std::string(name) + " --uninstall-extension procwarden.vsix >/dev/null 2>&1";
            std::system(cmd.c_str());
        }
    }

    bool purged = false;
    if (purge) {
        const fs::path dir = fs::current_path() / ".procwarden";
        if (fs::exists(dir)) {
            purged = fs::remove_all(dir, ec) > 0;
        }
    }

    std::printf("uninstalled:\n");
    std::printf("  [%s] LaunchAgent %s\n", plist_removed ? "x" : " ", agents.c_str());
    std::printf("  [x] %s/install.json\n", procwarden_home().c_str());
    if (!purge)
        std::printf("  [-] .procwarden/ kept (use --purge to delete project settings)\n");
    else
        std::printf("  [%s] .procwarden/ purged\n", purged ? "x" : " ");
    return 0;
}

}  // namespace pw
