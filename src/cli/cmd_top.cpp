#include <curses.h>

#include <time.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "cli.hpp"
#include "theme.hpp"
#include "pw/core/snapshot.hpp"

// `procwarden top` - the ncurses live view (the panel's terminal cousin).
//
// Keys
//   arrows        move the selection
//   p / r         pause / resume the selected session
//   x             terminate it - asks "are you sure?" first
//   X             force-terminate it, no question
//   q / Q         quit the dashboard (Q skips a pending confirmation)
//   Esc, Esc      quit - but ask "are you sure?" first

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

uint64_t now_ms() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ull +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ull;
}

// Colour pairs: 1 header, 2 green, 3 yellow, 4 red, 5 magenta(orange), 6 accent.
short band_pair(Band b) {
    switch (b) {
        case Band::Green: return 2;
        case Band::Yellow: return 3;
        case Band::Orange: return 5;
        case Band::Red: return 4;
    }
    return 0;
}

bool colors_on = false;

// A centred yes/no box. Returns true only for y/Y.
bool ask(const std::string& question, const std::vector<std::string>& hints) {
    const int w = 52;
    const int h = 3 + static_cast<int>(hints.size());
    if (LINES < h + 4 || COLS < w + 4) return false;  // no room: do nothing

    const int y = LINES / 2 - h / 2;
    const int x = COLS / 2 - w / 2;
    WINDOW* win = newwin(h, w, y, x);
    if (win == nullptr) return false;
    wtimeout(win, 60000);  // no answer for a minute = cancel, never a stuck screen
    keypad(win, TRUE);
    box(win, 0, 0);
    if (colors_on) wattron(win, COLOR_PAIR(1) | A_BOLD);
    mvwprintw(win, 1, 2, "%s", question.c_str());
    if (colors_on) wattroff(win, COLOR_PAIR(1) | A_BOLD);
    for (std::size_t i = 0; i < hints.size(); ++i)
        mvwprintw(win, 2 + static_cast<int>(i), 4, "%s", hints[i].c_str());
    wrefresh(win);

    bool answer = false;
    for (;;) {
        const int ch = wgetch(win);
        if (ch == ERR) break;  // gave up waiting: cancel rather than hang
        if (ch == 'y' || ch == 'Y') {
            answer = true;
            break;
        }
        if (ch == 'n' || ch == 'N' || ch == 27 || ch == 'q' || ch == 'Q') break;
    }
    delwin(win);
    touchwin(stdscr);
    redrawwin(stdscr);
    refresh();
    return answer;
}

// Sends one control message for the selected session; updates the message line.
void send_ctl(Client& client, int32_t op, int32_t sess, int nice, std::string& message) {
    PwMsg m = msg_make(op, kMtypeNormal, 0);
    m.sess_id = sess;
    m.root_pid = sess;
    m.a = nice;
    auto r = client.request(m, 1500);
    if (!r.ok())
        message = r.error().context;
    else if (r.value().a != kReplyOk)
        message = msg_text(r.value());
    else
        message = "ok: " + msg_text(r.value());
}

}  // namespace

int cmd_top(const std::vector<std::string>& args) {
    (void)args;

    auto client_r = Client::connect(true);
    if (!client_r.ok()) {
        std::fprintf(stderr, "procwarden top: %s\n", client_r.error().context.c_str());
        return 3;
    }
    Client client = std::move(client_r.value());

    initscr();
    cbreak();
    noecho();
    // Wake every 100 ms instead of spinning: a finite delay is what makes
    // ncurses assemble escape sequences (arrows), while a lone Esc still
    // arrives quickly for the double-Esc confirmation.
    wtimeout(stdscr, 100);  // the `timeout` macro has no window argument
    keypad(stdscr, TRUE);
#ifdef NCURSES_VERSION
    set_escdelay(50);
#endif
    curs_set(0);
    colors_on = theme::enabled() && has_colors();
    if (colors_on) {
        start_color();
        use_default_colors();
        init_pair(1, COLOR_CYAN, -1);     // header
        init_pair(2, COLOR_GREEN, -1);    // GREEN band
        init_pair(3, COLOR_YELLOW, -1);   // YELLOW band
        init_pair(4, COLOR_RED, -1);      // RED band
        init_pair(5, COLOR_MAGENTA, -1);  // ORANGE band
        init_pair(6, COLOR_BLUE, -1);     // accent (swap, notes)
    }

    StatusTable t {};
    int32_t sel_id = 0;
    std::string message = "arrows select - p pause - r resume - x terminate - q quit "
                          "(Esc Esc asks first, X/Q skip)";
    uint64_t last_esc = 0;
    int esc_state = 0;  // 0 none, 1 saw ESC, 2 saw ESC '[' (raw arrow bytes)

    while (true) {
        // Read first, act second: the very first keystroke must already see a
        // populated table, or "select the session and press x" silently fails.
        const bool have_data = client.refresh(t);
        const int ch = getch();

        // Always have a valid selection: start on the first session, and follow
        // the table if that session disappears (so `x` works without arrows).
        if (have_data) {
            int32_t first = 0;
            bool selected_still_there = false;
            for (const auto& s : t.sessions) {
                if (s.id == 0) continue;
                if (first == 0) first = s.id;
                if (s.id == sel_id) selected_still_there = true;
            }
            if (!selected_still_there) sel_id = first;
        }

        // ---- keys -----------------------------------------------------------
        // A terminal may hand an arrow over in either form: ncurses parsed it
        // (KEY_DOWN) or the raw bytes arrived one at a time (ESC, '[', 'B').
        // Accept both, otherwise selection silently never moves.
        int key = ch;
        bool popup_quit = false;
        if (esc_state == 1 && ch == '[') {
            esc_state = 2;
            key = -2;  // swallow, the final byte decides
        } else if (esc_state == 2 && (ch == 'A' || ch == 'B')) {
            key = (ch == 'A') ? KEY_UP : KEY_DOWN;
            esc_state = 0;
        } else {
            if (ch == 27) {
                esc_state = 1;
                // Esc twice within 1.2 s means "are you sure?"
                const uint64_t t = now_ms();
                if (last_esc != 0 && t - last_esc <= 1200) {
                    last_esc = 0;
                    popup_quit = true;
                } else {
                    last_esc = t;
                }
            } else {
                esc_state = 0;
            }
        }

        if (key == 'q' || key == 'Q') break;
        if (popup_quit) {
            if (ask("Are you sure you want to quit?",
                    {"y  quit the dashboard", "n  keep watching",
                     "(the daemon keeps running either way)"}))
                break;
        } else if (key == 'x' || key == 'X') {
            if (sel_id == 0) {
                message = "select a session first (arrow keys)";
            } else if (ch == 'X' ||
                       ask("Terminate session " + std::to_string(sel_id) + "?",
                           {"y  SIGTERM, then SIGKILL after the grace period",
                            "n  cancel"})) {
                send_ctl(client, OP_KILL, sel_id, 0, message);
            } else {
                message = "cancelled";
            }
        } else if (key == KEY_DOWN || key == KEY_UP) {
            std::vector<int32_t> ids;
            for (const auto& s : t.sessions)
                if (s.id != 0) ids.push_back(s.id);
            if (!ids.empty()) {
                auto it = std::find(ids.begin(), ids.end(), sel_id);
                int idx = it == ids.end() ? 0 : static_cast<int>(it - ids.begin());
                idx += (key == KEY_DOWN) ? 1 : -1;
                if (idx < 0) idx = static_cast<int>(ids.size()) - 1;
                if (idx >= static_cast<int>(ids.size())) idx = 0;
                sel_id = ids[static_cast<std::size_t>(idx)];
            }
        } else if (key == 'p' || key == 'r' || key == 'k') {
            if (sel_id == 0) {
                message = "select a session first (arrow keys)";
            } else if (key == 'p') {
                send_ctl(client, OP_PAUSE, sel_id, 0, message);
            } else if (key == 'r') {
                send_ctl(client, OP_RESUME, sel_id, 0, message);
            } else {
                if (ask("Kill session " + std::to_string(sel_id) + "?",
                        {"y  terminate it", "n  cancel"}))
                    send_ctl(client, OP_KILL, sel_id, 0, message);
                else
                    message = "cancelled";
            }
        }

        erase();

        if (!have_data) {
            attron(A_BOLD);
            mvprintw(0, 0, "waiting for procwardend...");
            attroff(A_BOLD);
            mvprintw(1, 0, "start it with: procwarden install");
            refresh();
            napms(500);
            continue;
        }

        // ---- header: RAM as percent, bar and number --------------------------
        const Band band = static_cast<Band>(t.sys.band);
        const double total = static_cast<double>(t.sys.total);
        const double used = static_cast<double>(t.sys.used);
        const double swap_total = static_cast<double>(t.sys.swap_total);
        const double swap_used = static_cast<double>(t.sys.swap_used);
        const int used_pct = total > 0.0 ? static_cast<int>(100.0 * used / total + 0.5) : 0;
        const int swap_pct =
            swap_total > 0.0 ? static_cast<int>(100.0 * swap_used / swap_total + 0.5) : 0;

        int row = 0;
        if (colors_on) attron(COLOR_PAIR(1) | A_BOLD);
        mvprintw(row, 0, "ProcWarden top");
        if (colors_on) attroff(COLOR_PAIR(1) | A_BOLD);
        printw("  mode=%s  pressure=%s  procs=%u  %s",
               t.sys.enforce ? "enforce" : "observe", pressure_name(t.sys.pressure_level),
               t.sys.processes, t.sys.pad & 1 ? "capacity set by hand"
                                              : "capacity auto-detected");
        ++row;

        // band word in the band's colour
        if (colors_on) attron(COLOR_PAIR(band_pair(band)) | A_BOLD);
        mvprintw(row, 0, "RAM %3d %%", used_pct);
        if (colors_on) attroff(COLOR_PAIR(band_pair(band)) | A_BOLD);
        printw(" [%s]  %s / %s   swap %3d %% [%s] %s / %s   cache %s",
               theme::bar(used, total, 18).c_str(), fmt_bytes(t.sys.used).c_str(),
               fmt_bytes(t.sys.total).c_str(), swap_pct,
               theme::bar(swap_used, swap_total, 12).c_str(),
               fmt_bytes(t.sys.swap_used).c_str(), fmt_bytes(t.sys.swap_total).c_str(),
               fmt_bytes(t.sys.cache).c_str());
        row += 1;

        // chart: the ring buffer, drawn as a one-line ASCII series
        std::vector<double> ring;
        for (int i = 0; i < kRingPoints; ++i)
            if (t.ring[i].t_usec != 0 && total > 0.0)
                ring.push_back(100.0 * static_cast<double>(t.ring[i].ram) / total);
        if (!ring.empty()) {
            mvprintw(row, 4, "%s", theme::sparkline(ring, COLS - 8).c_str());
            ++row;
        }

        mvprintw(row, 0, "normal range %.1f - %.1f GB (%s)", t.normal.low_gb, t.normal.high_gb,
                 t.normal.mode == 0 ? "learned" : "manual");
        row += 2;

        mvprintw(row, 0, "%-7s %-7s %-5s %-6s %-6s %-11s %-11s %s", "PID", "PPID", "SESS",
                 "PHASE", "STATE", "FOOTPRINT", "RSS", "ESC");
        ++row;

        const int proc_rows = LINES - row - 9;
        for (int i = 0; i < kMaxProcs && i < proc_rows; ++i) {
            const auto& p = t.procs[i];
            if (p.pid == 0) break;
            if (p.sess_id > 0) attron(A_BOLD);
            mvprintw(row++, 0, "%-7d %-7d %-5d %-6s %-6s %-11s %-11s %s", p.pid, p.ppid,
                     p.sess_id, phase_name(static_cast<Phase>(p.phase)), proc_state(p.state),
                     fmt_bytes(p.footprint).c_str(), fmt_bytes(p.rss).c_str(),
                     p.escaped ? "escaped" : "");
            if (p.sess_id > 0) attroff(A_BOLD);
        }

        int footer = LINES - 7;
        if (footer < row) footer = row;
        if (colors_on) attron(COLOR_PAIR(1) | A_BOLD);
        mvprintw(footer++, 0, "Sessions (arrows select)");
        if (colors_on) attroff(COLOR_PAIR(1) | A_BOLD);
        int shown = 0;
        for (const auto& s : t.sessions) {
            if (s.id == 0) continue;
            const bool selected = s.id == sel_id;
            const double pct_of_ram = total > 0.0 ? 100.0 * s.footprint / total : 0.0;
            const char* label = s.name[0] != '\0' ? s.name : s.project;
            char budget[64];
            budget[0] = '\0';
            if (s.budget_bytes > 0) {
                const double pct = 100.0 * static_cast<double>(s.footprint) /
                                   static_cast<double>(s.budget_bytes);
                std::snprintf(budget, sizeof(budget), "  budget %.1f GB [%s] %d%%",
                              static_cast<double>(s.budget_bytes) / (1024.0 * 1024 * 1024),
                              theme::bar(static_cast<double>(s.footprint),
                                         static_cast<double>(s.budget_bytes), 8)
                                  .c_str(),
                              static_cast<int>(pct + 0.5));
            }
            if (selected) attron(A_REVERSE);
            mvprintw(footer++, 0, "%s#%-2d %-9s %-14s %-9s %8s  %4.0f%% of RAM  usual %4.1f GB%s",
                     selected ? "> " : "  ", s.id, s.tool, label,
                     session_state_name(static_cast<SessionState>(s.state)),
                     fmt_bytes(s.footprint).c_str(), pct_of_ram, s.usual_gb, budget);
            if (selected) attroff(A_REVERSE);
            if (++shown >= 4) break;
        }
        if (shown == 0) mvprintw(footer++, 0, "  (none)");

        if (colors_on) attron(COLOR_PAIR(6));
        mvprintw(footer, 0, "%s", message.c_str());
        if (colors_on) attroff(COLOR_PAIR(6));

        refresh();
        napms(500);
    }

    endwin();
    return 0;
}

}  // namespace pw
