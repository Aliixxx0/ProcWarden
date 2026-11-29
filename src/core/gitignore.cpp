#include "pw/core/gitignore.hpp"

namespace pw {
namespace {

std::string trim(const std::string& s) {
    std::string out = s;
    while (!out.empty() && (out.back() == '\r' || out.back() == ' ' || out.back() == '\t'))
        out.pop_back();
    return out;
}

}  // namespace

std::vector<std::string> apply_gitignore(const std::vector<std::string>& lines, bool shared) {
    // local ignores the whole folder; shared keeps rules but not machine data.
    const std::string wanted = shared ? ".procwarden/history/" : ".procwarden/";
    const std::string unwanted = shared ? ".procwarden/" : ".procwarden/history/";

    std::vector<std::string> out;
    out.reserve(lines.size() + 2);
    for (const auto& raw : lines) {
        const std::string line = trim(raw);
        // Our block is rewritten as a whole so switching storage is a no-op
        // on the second run (idempotent).
        if (line == "# ProcWarden" || line == wanted || line == unwanted) continue;
        out.push_back(raw);
    }

    if (!out.empty() && !out.back().empty()) out.push_back("");
    out.push_back("# ProcWarden");
    out.push_back(wanted);
    return out;
}

}  // namespace pw
