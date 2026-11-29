#pragma once

#include <string>
#include <vector>

namespace pw {

// Pure .gitignore editor (Phase 7).
// local  -> ignore the whole ".procwarden/" folder.
// shared -> ignore only ".procwarden/history/" so rules travel with the repo
//           while machine data does not. Switching storage replaces the line.
std::vector<std::string> apply_gitignore(const std::vector<std::string>& lines, bool shared);

}  // namespace pw
