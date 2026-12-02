#include "cli.hpp"
#include "theme.hpp"

#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <string>

#include <nlohmann/json.hpp>

namespace pw {
namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;

uint64_t now_usec() {
    struct timeval tv {};
    gettimeofday(&tv, nullptr);
    return static_cast<uint64_t>(tv.tv_sec) * 1000000ull +
           static_cast<uint64_t>(tv.tv_usec);
}

const char* band_str(Band b) {
    switch (b) {
        case Band::Green: return "green";
        case Band::Yellow: return "yellow";
        case Band::Orange: return "orange";
        case Band::Red: return "red";
    }
    return "?";
}

}  // namespace

Result<Client> Client::connect(bool need_shm) {
    auto keys = ipc_keys();
    if (!keys.ok()) return Result<Client>::err(keys.error().code, keys.error().context);

    auto q = MsgQueue::open(keys.value().queue_key);
    if (!q.ok()) return Result<Client>::err(ENOENT, "daemon not running (msgget)");

    Client c;
    c.queue = std::move(q.value());

    if (need_shm) {
        auto s = ShmSegment::open(keys.value().shm_key);
        if (!s.ok()) return Result<Client>::err(ENOENT, "daemon not running (shmget)");
        c.shm = std::move(s.value());
        auto mapped = c.shm.attach(true);
        if (!mapped.ok()) return Result<Client>::err(mapped.error().code, "shmat");
        c.table = static_cast<StatusTable*>(mapped.value());
        if (c.table->header.magic != kStatusMagic)
            return Result<Client>::err(EINVAL, "status table not initialised");
    }
    return c;
}

bool Client::reopen() {
    auto keys = ipc_keys();
    if (!keys.ok()) return false;

    auto q = MsgQueue::open(keys.value().queue_key);
    if (!q.ok()) return false;
    queue = std::move(q.value());

    if (table != nullptr) {
        auto s = ShmSegment::open(keys.value().shm_key);
        if (!s.ok()) {
            table = nullptr;
            return false;
        }
        auto mapped = s.value().attach(true);
        if (!mapped.ok()) {
            table = nullptr;
            return false;
        }
        ShmSegment previous = std::move(shm);  // detaches the old mapping
        shm = std::move(s.value());
        (void)previous;
        table = static_cast<StatusTable*>(mapped.value());
    }
    return true;
}

Result<PwMsg> Client::request(PwMsg msg, int timeout_ms) {
    // Drop replies from a previous timed-out request.
    PwMsg stale {};
    for (int i = 0; i < 16; ++i) {
        auto got = queue.recv(&stale, sizeof(stale), static_cast<long>(getpid()), IPC_NOWAIT);
        if (!got.ok()) break;
    }

    msg.client_pid = static_cast<int32_t>(getpid());
    msg.mtype = kMtypeNormal;
    auto sent = queue.send(&msg, sizeof(msg), msg.mtype, IPC_NOWAIT);
    if (!sent.ok()) {
        // The daemon restarted: our msqid is stale. Reopen by key and retry.
        if (!reopen())
            return Result<PwMsg>::err(sent.error().code, sent.error().context);
        sent = queue.send(&msg, sizeof(msg), msg.mtype, IPC_NOWAIT);
        if (!sent.ok())
            return Result<PwMsg>::err(sent.error().code, sent.error().context);
    }

    const uint64_t deadline =
        now_usec() + static_cast<uint64_t>(std::max(timeout_ms, 1)) * 1000ull;
    while (now_usec() < deadline) {
        PwMsg reply {};
        auto got = queue.recv(&reply, sizeof(reply), static_cast<long>(getpid()), IPC_NOWAIT);
        if (got.ok()) {
            if (reply.op == OP_REPLY) return reply;
            continue;
        }
        if (got.error().code != ENOMSG)
            return Result<PwMsg>::err(got.error().code, got.error().context);
        usleep(2000);
    }
    return Result<PwMsg>::err(ETIMEDOUT, "no reply from procwardend");
}

bool Client::refresh(StatusTable& out) const {
    if (table == nullptr) return false;
    if (!status_copy(table, &out)) return false;
    return out.header.magic == kStatusMagic && out.header.version == kStatusVersion;
}

void cli_sleep_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts {};
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = static_cast<long>(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

std::string fmt_bytes(uint64_t bytes) {
    char buf[64];
    if (bytes >= 1024ull * 1024 * 1024) {
        std::snprintf(buf, sizeof(buf), "%.1f GiB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ull * 1024) {
        std::snprintf(buf, sizeof(buf), "%.1f MiB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::string fmt_gb(uint64_t bytes) { return fmt_bytes(bytes); }

std::string hash_hex(uint64_t hash) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(hash));
    return buf;
}

std::string which_command(const std::string& name) {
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

void print_status_line(const StatusTable& t) {
    const Band band = static_cast<Band>(t.sys.band);
    const double total = static_cast<double>(t.sys.total);
    const double used = static_cast<double>(t.sys.used);
    const double swap = static_cast<double>(t.sys.swap_used);
    const double swap_total = static_cast<double>(t.sys.swap_total);
    const double avail = total > 0 ? total - used : 0.0;

    std::printf("%s%s%s %s used %s (%s of RAM)  swap %s (%s)  cache %s  procs %u  avail %s\n",
                theme::band_color(band), band_str(band), theme::reset(),
                t.sys.enforce ? "enforce" : "observe", fmt_bytes(t.sys.used).c_str(),
                theme::percent(used, total).c_str(), fmt_bytes(t.sys.swap_used).c_str(),
                theme::percent(swap, swap_total).c_str(), fmt_bytes(t.sys.cache).c_str(),
                t.sys.processes, theme::percent(avail, total).c_str());
}

void draw_dashboard(const StatusTable& t) {
    const Band band = static_cast<Band>(t.sys.band);
    const bool capacity_by_hand = (t.sys.pad & 1) != 0;
    const double total = static_cast<double>(t.sys.total);
    const double used = static_cast<double>(t.sys.used);
    const double swap_total = static_cast<double>(t.sys.swap_total);
    const double swap_used = static_cast<double>(t.sys.swap_used);

    if (theme::enabled()) std::printf("\x1b[2J\x1b[H");
    std::printf("%sProcWarden LIVE%s  mode=%s  pressure=%s\n", theme::live_head(),
                theme::reset(), t.sys.enforce ? "enforce" : "observe",
                pressure_name(t.sys.pressure_level));

    // RAM: percent, bar, number, and where the capacity came from.
    std::printf("%sRAM%s   %s%-5s%s [%s]  %s / %s  %s\n", theme::bold(), theme::reset(),
                theme::band_color(band), theme::percent(used, total).c_str(), theme::reset(),
                theme::bar(used, total, 20, theme::band_color(band)).c_str(),
                fmt_bytes(used).c_str(), fmt_bytes(total).c_str(),
                capacity_by_hand ? "capacity set by hand" : "capacity auto-detected");

    // The chart the brief asks for: the last 120 samples of RAM.
    std::vector<double> ram_ring;
    std::vector<double> swap_ring;
    for (int i = 0; i < kRingPoints; ++i) {
        const StatusRing& r = t.ring[i];
        if (r.t_usec == 0 || total <= 0.0) continue;
        ram_ring.push_back(100.0 * static_cast<double>(r.ram) / total);
        if (swap_total > 0.0)
            swap_ring.push_back(100.0 * static_cast<double>(r.swap) / swap_total);
    }
    if (!ram_ring.empty())
        std::printf("      %s%s%s  %slast 120 s%s\n", theme::band_color(band),
                    theme::sparkline(ram_ring).c_str(), theme::reset(), theme::dim(),
                    theme::reset());

    // Swap: same treatment, because swap is what bites first.
    const char* swap_color =
        swap_total > 0.0 && swap_used / swap_total > 0.5 ? theme::warn() : theme::accent();
    std::printf("%sSWAP%s  %s%-5s%s [%s]  %s / %s\n", theme::bold(), theme::reset(), swap_color,
                theme::percent(swap_used, swap_total).c_str(), theme::reset(),
                theme::bar(swap_used, swap_total, 20, swap_color).c_str(),
                fmt_bytes(t.sys.swap_used).c_str(), fmt_bytes(t.sys.swap_total).c_str());
    if (!swap_ring.empty())
        std::printf("      %s%s%s\n", theme::dim(), theme::sparkline(swap_ring).c_str(),
                    theme::reset());

    // Cached files: the memory the kernel can drop without touching anyone.
    std::printf("%sCACHE%s %s  %sfile cache the kernel can drop on its own%s\n", theme::bold(),
                theme::reset(), fmt_bytes(t.sys.cache).c_str(), theme::dim(), theme::reset());

    std::printf("%sPROCS%s %u  %snormal range %.1f - %.1f GB (%s)%s\n", theme::bold(),
                theme::reset(), t.sys.processes, theme::dim(), t.normal.low_gb, t.normal.high_gb,
                t.normal.mode == 0 ? "learned" : "manual", theme::reset());
    const std::string detail = "free " + fmt_bytes(t.sys.phys_free) + "   compressed " +
                               fmt_bytes(t.sys.compressed) + theme::reset();
    std::printf("%s%s\n", theme::dim(), detail.c_str());
    std::fflush(stdout);

    std::printf("\n%sSessions%s  %sids are what `procwarden ctl <id>` takes%s\n",
                theme::live_head(), theme::reset(), theme::dim(), theme::reset());
    int rows = 0;
    for (const auto& s : t.sessions) {
        if (s.id == 0) continue;
        const double pct_of_ram =
            total > 0.0 ? 100.0 * static_cast<double>(s.footprint) / total : 0.0;
        const char* ratio_color = s.ratio >= 2.0 ? theme::bad()
                                 : s.ratio >= 1.0 ? theme::warn()
                                                  : theme::ok();
        const std::string owner =
            s.owner_alive ? std::string("ok")
                          : (theme::enabled()
                                 ? std::string(theme::bad()) + "lost" + theme::reset()
                                 : std::string("lost"));
        const std::string label =
            s.name[0] != '\0'
                ? std::string(s.name, strnlen(s.name, sizeof(s.name)))
                : std::string(s.project, strnlen(s.project, sizeof(s.project)));
        std::string budget_note;
        if (s.budget_bytes > 0) {
            const bool over = s.footprint > s.budget_bytes;
            char buf[96];
            std::snprintf(buf, sizeof(buf), "  budget %.1f GB [%s] %s",
                          static_cast<double>(s.budget_bytes) / kGiB,
                          theme::bar(static_cast<double>(s.footprint),
                                     static_cast<double>(s.budget_bytes), 10,
                                     over ? theme::bad() : theme::ok())
                              .c_str(),
                          theme::percent(static_cast<double>(s.footprint),
                                         static_cast<double>(s.budget_bytes))
                              .c_str());
            budget_note = buf;
        }
        std::printf(
            "  #%-2d %-9s %-14s %-9s %8s  %4.0f%% of RAM  usual %4.1f GB  %sratio %4.2f%s  "
            "owner %s%s\n",
            s.id, s.tool, label.c_str(),
            session_state_name(static_cast<SessionState>(s.state)),
            fmt_bytes(s.footprint).c_str(), pct_of_ram, s.usual_gb, ratio_color, s.ratio,
            theme::reset(), owner.c_str(), budget_note.c_str());
        ++rows;
    }
    if (rows == 0)
        std::printf("  %s(no sessions - start one with: procwarden run -- <command>)%s\n",
                    theme::dim(), theme::reset());

    std::printf("\n%sLanes%s\n", theme::live_head(), theme::reset());
    rows = 0;
    for (const auto& a : t.agents) {
        if (a.sess_id == 0) continue;
        const char* status_text = a.status == 0 ? "active" : (a.status == 1 ? "idle" : "done");
        const char* status_color = a.status == 0 ? theme::ok()
                                  : a.status == 1 ? theme::warn()
                                                  : theme::dim();
        std::printf("  #%-2d %-7s %s%s%s %8s (idle %s)\n", a.sess_id,
                    phase_name(static_cast<Phase>(a.phase)), status_color, status_text,
                    theme::reset(), fmt_bytes(a.footprint).c_str(),
                    fmt_bytes(a.idle_bytes).c_str());
        ++rows;
    }
    if (rows == 0) std::printf("  %s(none)%s\n", theme::dim(), theme::reset());

    if (t.cleanup.state != 0) {
        std::printf("\nCleanup %s  hash %s\n",
                    t.cleanup.state == static_cast<uint8_t>(CleanupState::Ready)
                        ? "ready"
                        : (t.cleanup.state == static_cast<uint8_t>(CleanupState::Clearing)
                               ? "clearing"
                               : (t.cleanup.state == static_cast<uint8_t>(CleanupState::Freed)
                                      ? "freed"
                                      : "failed")),
                    hash_hex(t.cleanup.plan_hash).c_str());
        for (int i = 0; i < t.cleanup.count; ++i) {
            const auto& item = t.cleanup.items[i];
            std::printf("  %-6s %-40s %8s  %s\n",
                        item.kind == static_cast<uint8_t>(ItemKind::Ram) ? "RAM" : "DISK",
                        item.label, fmt_bytes(item.bytes).c_str(),
                        item.status == 0 ? "ready"
                                         : (item.status == 1 ? "clearing"
                                                             : (item.status == 2 ? "freed" : "failed")));
        }
    }
    std::fflush(stdout);
}

}  // namespace pw
