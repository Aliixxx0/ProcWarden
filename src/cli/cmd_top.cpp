#include <curses.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "cli.hpp"
#include "pw/core/snapshot.hpp"

namespace pw {
namespace {

const char* proc_state(uint8_t s) {
    switch (static_cast<ProcState>(s)) {
        case ProcState::Running: return "R";
        case ProcState::Sleeping: return "S";
        case ProcState::Stopped: return "T";
        case ProcState::Zombie: return "Z";
        case ProcState::Other: break;
    }
    return "?";
}

}  // namespace

int cmd_top(const std::vector<std::string>& args) {
    (void)args;

    auto client = Client::connect(true);
    if (!client.ok()) {
        std::fprintf(stderr, "procwarden top: %s\n", client.error().context.c_str());
        return 3;
    }

    initscr();
    cbreak();
    noecho();
    nodelay(stdscr, TRUE);
    curs_set(0);

    StatusTable t {};
    bool running = true;
    int32_t sel_id = 0;
    bool confirm_kill = false;
    std::string message = "arrows select · p pause · r resume · k kill · q quit";

    auto send_ctl = [&](int32_t op, int32_t sess, int nice) -> std::string {
        PwMsg m = msg_make(op, kMtypeNormal, 0);
        m.sess_id = sess;
        m.root_pid = sess;
        m.a = nice;
        auto r = client.value().request(m, 1000);
        if (!r.ok()) return r.error().context;
        if (r.value().a != kReplyOk) return msg_text(r.value());
        return "ok: " + msg_text(r.value());
    };

    while (running) {
        const int ch = getch();
        if (ch == 'q' || ch == 'Q') break;

        if (ch == KEY_DOWN || ch == KEY_UP) {
            // Move the selection among the sessions currently published.
            std::vector<int32_t> ids;
            for (const auto& s : t.sessions)
                if (s.id != 0) ids.push_back(s.id);
            if (!ids.empty()) {
                auto it = std::find(ids.begin(), ids.end(), sel_id);
                int idx = it == ids.end() ? 0 : static_cast<int>(it - ids.begin());
                idx += (ch == KEY_DOWN) ? 1 : -1;
                if (idx < 0) idx = static_cast<int>(ids.size()) - 1;
                if (idx >= static_cast<int>(ids.size())) idx = 0;
                sel_id = ids[static_cast<std::size_t>(idx)];
                confirm_kill = false;
            }
        } else if (ch == 'p' || ch == 'r' || ch == 'k') {
            if (sel_id == 0) {
                message = "select a session first";
            } else if (ch == 'p') {
                message = send_ctl(OP_PAUSE, sel_id, 0);
                confirm_kill = false;
            } else if (ch == 'r') {
                message = send_ctl(OP_RESUME, sel_id, 0);
                confirm_kill = false;
            } else if (!confirm_kill) {
                confirm_kill = true;
                message = "press k again to confirm kill of session " + std::to_string(sel_id);
            } else {
                message = send_ctl(OP_KILL, sel_id, 0);
                confirm_kill = false;
            }
        } else if (ch != ERR) {
            confirm_kill = false;
        }

        erase();
        if (!client.value().refresh(t)) {
            mvprintw(0, 0, "waiting for procwardend...");
            refresh();
            napms(500);
            continue;
        }

        const double total_gb =
            static_cast<double>(t.sys.total) / (1024.0 * 1024.0 * 1024.0);
        const double used_gb =
            static_cast<double>(t.sys.used) / (1024.0 * 1024.0 * 1024.0);
        const double swap_gb =
            static_cast<double>(t.sys.swap_used) / (1024.0 * 1024.0 * 1024.0);

        int row = 0;
        mvprintw(row++, 0,
                 "ProcWarden  %-6s  %-7s  used %.1f/%.1f GiB  swap %.1f GiB  procs %u  "
                 "pressure %s",
                 band_name(static_cast<Band>(t.sys.band)),
                 t.sys.enforce ? "enforce" : "observe", used_gb, total_gb, swap_gb,
                 t.sys.processes, pressure_name(t.sys.pressure_level));
        mvprintw(row++, 0, "%s", message.c_str());
        mvprintw(row++, 0, "");
        mvprintw(row++, 0, "%-7s %-7s %-5s %-6s %-6s %-11s %-11s %s", "PID", "PPID", "SESS",
                 "PHASE", "STATE", "FOOTPRINT", "RSS", "ESC");

        const int proc_rows = LINES - row - 8;
        for (int i = 0; i < kMaxProcs && i < proc_rows; ++i) {
            const auto& p = t.procs[i];
            if (p.pid == 0) break;
            mvprintw(row++, 0, "%-7d %-7d %-5d %-6s %-6s %-11s %-11s %s", p.pid, p.ppid,
                     p.sess_id, phase_name(static_cast<Phase>(p.phase)), proc_state(p.state),
                     fmt_bytes(p.footprint).c_str(), fmt_bytes(p.rss).c_str(),
                     p.escaped ? "escaped" : "");
        }

        int footer = LINES - 7;
        if (footer < row) footer = row;
        mvprintw(footer++, 0, "Sessions:");
        int shown = 0;
        for (const auto& s : t.sessions) {
            if (s.id == 0) continue;
            mvprintw(footer++, 0, "%s#%-2d %-9s %-16s %-8s %10s  usual %.1f GB  ratio %.2f",
                     s.id == sel_id ? "> " : "  ", s.id, s.tool, s.project,
                     session_state_name(static_cast<SessionState>(s.state)),
                     fmt_bytes(s.footprint).c_str(), s.usual_gb, s.ratio);
            if (++shown >= 4) break;
        }
        if (shown == 0) mvprintw(footer++, 0, "  (none)");

        refresh();
        napms(500);
    }

    endwin();
    return 0;
}

}  // namespace pw
