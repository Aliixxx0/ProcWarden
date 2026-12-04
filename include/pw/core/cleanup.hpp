#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pw/config.hpp"
#include "pw/core/registry.hpp"
#include "pw/core/session.hpp"
#include "pw/ipc/status_table.hpp"

namespace pw {

struct CacheInfo {
    std::string label;    // "npm", "pnpm", "bun", "biome"
    std::string path;
    uint64_t bytes = 0;
    std::string command;  // tool's own clear command, if any
};

struct PortInfo {
    uint16_t port = 0;
    int32_t pid = 0;
    int32_t sess_id = 0;
    uint64_t bytes = 0;
    std::string project;
    bool leftover = false;  // registered session is OWNER_LOST / detached
};

struct CleanupItem {
    ItemKind kind = ItemKind::Ram;
    std::string label;
    std::string detail;
    uint64_t bytes = 0;
    int32_t sess_id = 0;
    std::vector<ProcRef> pids;
    std::string command;  // disk items: run this (or empty -> safe rm -rf)
    bool whole_session = false;  // safe to signal the process group
};

// One process row offered to the planner as a possible stray Biome linter
// process. The daemon gathers these (libproc + KERN_PROCARGS2); the decision
// itself is the pure is_stray_biome_process() below, so the whole path is
// unit-testable without touching the process table.
struct StrayProc {
    int32_t pid = 0;
    uint64_t start_sec = 0;
    uint64_t start_usec = 0;
    uint64_t footprint = 0;  // ri_phys_footprint of the row, summed into the item
    std::string exe;         // resolved executable path (proc_pidpath/argv[0])
    std::vector<std::string> argv;
    std::string cwd;
};

// Pure, syscall-free: does this row describe a stray Biome linter process
// (server or LSP proxy)? The executable's basename must be exactly "biome"
// and argv must carry a biome-server marker (__run_server or lsp-proxy) as a
// real argument. Apple's Biome-framework daemons (biometrickitd, biomed) and
// anything under /System or /usr are rejected outright - never ours to signal
// (safety invariant 7).
bool is_stray_biome_process(const std::string& exe, const std::vector<std::string>& argv);

struct CleanupInput {
    std::vector<Session> sessions;
    std::vector<PortInfo> ports;
    std::vector<CacheInfo> caches;
    std::vector<StrayProc> strays;  // candidates; filtered by is_stray_biome_process
    std::vector<std::string> include;
    bool include_ram = true;
    bool include_disk = true;
};

struct CleanupPlan {
    uint64_t hash = 0;
    std::vector<CleanupItem> items;
    uint64_t ram_bytes = 0;
    uint64_t disk_bytes = 0;
};

// Pure planner: which processes/caches would be cleaned, how much each frees.
// Only Done/OwnerLost sessions and idle lanes of active sessions are RAM
// candidates; active work is never included.
CleanupPlan plan_cleanup(const CleanupInput& in);

// SHA-256 over a canonical serialization; first 8 bytes as a uint64.
uint64_t plan_hash(const std::vector<CleanupItem>& items);

// Identity-only hash: kind, label, detail, session, pids and command. Sizes
// drift every sample, so approval compares this and executes a fresh plan.
uint64_t item_identity_hash(const std::vector<CleanupItem>& items);

std::string plan_summary(const CleanupPlan& p);

// Copies the plan into the shared-memory cleanup block (labels truncated).
void fill_status_cleanup(StatusCleanup& out, const CleanupPlan& plan);

}  // namespace pw
