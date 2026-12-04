#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pw/config.hpp"
#include "pw/core/discovery.hpp"
#include "pw/core/snapshot.hpp"
#include "pw/ipc/protocol.hpp"
#include "pw/ipc/status_table.hpp"
#include "pw/ipc/stream.hpp"
#include "pw/os/msgq.hpp"
#include "pw/os/shm.hpp"

namespace pw {

// Thin IPC client: one request/reply over the System V queue plus a read-only
// mapping of the status table.
struct Client {
    MsgQueue queue;
    ShmSegment shm;
    StatusTable* table = nullptr;

    Client() = default;
    ~Client() = default;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    Client(Client&&) = default;
    Client& operator=(Client&&) = default;

    static Result<Client> connect(bool need_shm);
    Result<PwMsg> request(PwMsg msg, int timeout_ms);
    bool refresh(StatusTable& out) const;
    // Re-opens the queue (and the status table) by key. The daemon recreates
    // both at startup, so a client that outlives a restart must re-attach.
    bool reopen();
};

std::string fmt_bytes(uint64_t bytes);
std::string fmt_gb(uint64_t bytes);
std::string hash_hex(uint64_t hash);
// Absolute path of an executable on PATH, or "" (used by install and doctor).
std::string which_command(const std::string& name);
void cli_sleep_ms(int ms);
// status_to_json() is declared in pw/ipc/stream.hpp - its single definition
// lives in src/ipc/stream.cpp (CONTEXT §5 warns against a second one).
void draw_dashboard(const StatusTable& t);
void print_status_line(const StatusTable& t);

int cmd_run(const std::vector<std::string>& args);
int cmd_init(const std::vector<std::string>& args);
int cmd_settings(const std::vector<std::string>& args);
int cmd_set(const std::vector<std::string>& args);
int cmd_doctor(const std::vector<std::string>& args);
int cmd_history(const std::vector<std::string>& args);
int cmd_watch(const std::vector<std::string>& args);
int cmd_status(const std::vector<std::string>& args);
int cmd_ctl(const std::vector<std::string>& args);
// Phase 6 session discovery (src/cli/cmd_discover.cpp): read-only listing of
// the .procwarden/sessions.json watch list.
int cmd_discover(const std::vector<std::string>& args);
// Discovery helpers shared by `discover` and `ctl adopt --id`.
Result<std::vector<SessionRule>> load_watch_rules(const std::string& project_dir);
ScanProc scan_proc_of(const ProcInfo& p, bool need_cwd, bool need_argv);
int cmd_cleanup(const std::vector<std::string>& args);
int cmd_top(const std::vector<std::string>& args);
// First-run "every session vs specific agents" choice (src/cli/cmd_setup.cpp).
int cmd_setup(const std::vector<std::string>& args);
int cmd_install(const std::vector<std::string>& args, const std::string& self_path);
int cmd_uninstall(const std::vector<std::string>& args, const std::string& self_path);

}  // namespace pw
