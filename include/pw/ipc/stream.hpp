#pragma once

#include <string>

#include "pw/ipc/status_table.hpp"

namespace pw {

// One JSON object per line, mirroring the shared-memory table (spec 3.4).
// include_procs=false keeps the `procs` key but leaves it an empty array -
// the rows are what makes a line ~100 KB (spec 3, `watch --json --no-procs`).
std::string status_to_json(const StatusTable& t, bool include_procs = true);

}  // namespace pw
