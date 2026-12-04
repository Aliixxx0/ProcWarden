#!/usr/bin/env python3
"""Generate docs/ProcWarden_Report.pdf - the project report with flow diagrams,
terminal-layout figures and the measured numbers.

Self-contained: uses only matplotlib + PIL (both already present). No LaTeX,
no external diagram tool. Reproduce with:  python3 tools/report_pdf.py
"""
import re
import datetime

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch

ACCENT = "#1f5f8b"
SOFT = "#eaf2fb"
GREEN = "#1e7d32"
AMBER = "#b7791f"
RED = "#b02418"
GREY = "#666666"


def strip_ansi(s: str) -> str:
    return re.sub(r"\x1b\[[0-9;]*m", "", s)


# --------------------------------------------------------------------------
# Flow diagram helpers
# --------------------------------------------------------------------------
def box(ax, x, y, w, h, text, fc=SOFT, ec=ACCENT, fs=8, bold=False):
    ax.add_patch(FancyBboxPatch((x, y), w, h, boxstyle="round,pad=0.015",
                                fc=fc, ec=ec, lw=1.2, zorder=3))
    ax.text(x + w / 2, y + h / 2, text, ha="center", va="center", fontsize=fs,
            weight="bold" if bold else "normal", zorder=4)


def arrow(ax, x1, y1, x2, y2, color=ACCENT, lw=1.4, style="-|>"):
    ax.add_patch(FancyArrowPatch((x1, y1), (x2, y2), arrowstyle=style,
                                 color=color, lw=lw, zorder=2,
                                 mutation_scale=12))


def diagram_frame(title):
    fig, ax = plt.subplots(figsize=(10, 5.6))
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 5.6)
    ax.axis("off")
    ax.set_title(title, fontsize=11, weight="bold", color=ACCENT, pad=8)
    return fig, ax


# --------------------------------------------------------------------------
# Terminal-layout figure: render a monospace block with a faux window frame
# --------------------------------------------------------------------------
def terminal_figure(title, text, note=""):
    text = strip_ansi(text)
    lines = text.splitlines()
    n = len(lines)
    fig = plt.figure(figsize=(9.2, 0.32 * n + 1.0))
    ax = fig.add_axes([0, 0, 1, 1])
    ax.axis("off")
    ax.add_patch(plt.Rectangle((0.02, 0.06), 0.96, 0.9, fc="#0f1420", ec="#333", lw=1))
    ax.add_patch(plt.Rectangle((0.02, 0.86), 0.96, 0.10, fc="#1a2233", ec="#333", lw=1))
    ax.text(0.05, 0.90, title, color="#9fd3ff", fontsize=9, family="monospace", weight="bold", va="center")
    # three fake traffic-light dots
    for dx, c in [(0.045, "#ff5f57"), (0.075, "#febc2e"), (0.105, "#28c840")]:
        ax.add_patch(plt.Circle((0.90 + dx, 0.91), 0.008, color=c, zorder=5))
    ax.text(0.05, 0.82, "\n".join(lines), color="#e6edf3", fontsize=7.5,
            family="monospace", va="top", ha="left", linespacing=1.25)
    if note:
        ax.text(0.05, 0.02, note, color=GREY, fontsize=7.5, va="center")
    return fig


# --------------------------------------------------------------------------
# Content
# --------------------------------------------------------------------------
STATUS = (
    "yellow observe used 10.0 GiB (62 % of RAM)  swap 5.8 GiB (83 %)  cache 5.5 GiB  "
    "procs 442  avail 38 %"
)

WATCH = (
    "ProcWarden LIVE  mode=observe  pressure=normal\n"
    "RAM   62 % [############........]  10.0 GiB / 16.0 GiB  capacity auto-detected\n"
    "      *@ .-%#*  last 120 s\n"
    "SWAP  83 % [#################...]   5.8 GiB / 7.0 GiB\n"
    "      (chart)\n"
    "CACHE 5.5 GiB  file cache the kernel can drop on its own\n"
    "PROCS 442  normal range 5.0 - 9.0 GB (learned)\n"
    "free 163.8 MiB   compressed 2.4 GiB\n"
    "\n"
    "Sessions  ids are what `procwarden ctl <id>` takes\n"
    "  #1 opencode  demo  active  80.0 MiB  1% of RAM  usual 0.1 GB  ratio 0.80  owner ok\n"
    "Lanes\n"
    "  #1 Build  active  80.0 MiB (idle 0 B)\n"
)

HISTORY = (
    "ProcWarden history  last 7 day(s)\n"
    "\n"
    "  files         1                        2026-12-04 .. 2026-12-04\n"
    "  used          min 8.0  avg 10.0  max 12.0 GB   241 samples\n"
    "  normal range  5.0 - 9.0 GB               manual - learning needs 24 h\n"
    "  swap          max 7.0 GB                 page-outs peak here\n"
    "\n"
    "chart  Dec 04 .. Dec 04\n"
    "  used +-*:%*@+- *:=+*.--% -%##.=+#+-%-*++#@#=%=#%*##-# =@**+:*=+*%  8.0 .. 12.0 GB\n"
    "  swap +=-+#.== +#-+=*#+ +*@@***+*=*=..+.*+=@*.*=*+==+ +-+*:=-=+-:#  0 .. 7.0 GB\n"
)

SETTINGS = (
    "ProcWarden settings\n"
    "\n"
    "Capacity\n"
    "  ram            16.0 GB   auto-detected from hw.memsize\n"
    "  normal range   5.0 - 9.0 GB  learned from history\n"
    "Sessions\n"
    "  agents         4         sessions allowed at the same time (1-64)\n"
    "Output\n"
    "  errors         normal    quiet | normal | verbose\n"
    "  alerts         balanced  how chatty the reminders are\n"
    "  notify         off       no desktop notifications\n"
    "Policy\n"
    "  policy         observe   logs only - never acts by itself (default)\n"
    "  cleanup        always ask  nothing is deleted without your approval\n"
    "  idle           30s       a lane counts as idle after this much quiet\n"
    "Tuning\n"
    "  sample 1000ms · growth 2.0 MB/s · grace 5s · budget-cap 25%\n"
)

DOCTOR = (
    "ProcWarden doctor\n"
    "\n"
    "  ok   graphify library   /opt/homebrew/bin/graphify\n"
    "  ok   project graph      graphify-out/GRAPH_REPORT.md\n"
    "  ok   daemon             running, sample 12, 0.4 s old, mode=observe\n"
    "  ok   message queue      queue open, msg_qbytes=2048 bytes\n"
    "  ok   status table       38840 bytes\n"
    "  ok   config             loaded: ram=auto agents=4 errors=normal policy=observe\n"
    "  warn history            1 files (0 days old)\n"
    "  ok   registry           0 sessions would be restored\n"
    "  warn disk space         9 % free on /\n"
    "  ok   memory             10.0 GiB used of 16.0 GiB\n"
)


def main():
    out = "docs/ProcWarden_Report.pdf"
    today = datetime.date.today().isoformat()

    with PdfPages(out) as pdf:
        # ------------------------------------------------------------- 1. title
        fig = plt.figure(figsize=(10, 6))
        ax = fig.add_axes([0, 0, 1, 1])
        ax.axis("off")
        ax.add_patch(plt.Rectangle((0, 0), 1, 0.14, color=ACCENT))
        ax.text(0.5, 0.082, "ProcWarden", color="white", fontsize=34, weight="bold",
                ha="center", va="center")
        ax.text(0.5, 0.72, "A memory warden for AI coding sessions on macOS",
                fontsize=16, ha="center", va="center", color="#333")
        ax.text(0.5, 0.63, "ICS433 Operating Systems lab project (KFUPM)  ·  C++20 core on Labs 3-6",
                fontsize=11, ha="center", va="center", color=GREY)
        ax.text(0.5, 0.5, "flow · efficiency · publication readiness · install verification",
                fontsize=12, ha="center", va="center", color=GREY)
        ax.text(0.5, 0.30, "daemon procwardend · CLI procwarden · simulator pw-sim · tests pw-tests",
                fontsize=10, ha="center", va="center", color=GREY)
        ax.text(0.5, 0.18, f"generated {today}  ·  branch production (CI green)",
                fontsize=9, ha="center", va="center", color=GREY)
        pdf.savefig(fig)
        plt.close(fig)

        # ------------------------------------------------- 2. flow: system
        fig, ax = diagram_frame("1 · The flow — one daemon, three threads, two IPC objects")
        box(ax, 0.2, 4.6, 1.7, 0.7, "pw-sim\n(simulator)", fc="#fdf6e3", ec=AMBER, bold=True)
        box(ax, 0.2, 2.8, 1.7, 0.7, "procwarden run\n(launcher)", bold=True)
        box(ax, 3.2, 3.8, 3.0, 1.6, "procwardend  (daemon)\n\n monitor   command   enforcer\nthreads", bold=True)
        box(ax, 7.2, 4.7, 2.4, 0.7, "message queue\n(msgsnd/msgrcv)")
        box(ax, 7.2, 3.6, 2.4, 0.7, "shared memory\n(status table)")
        box(ax, 3.2, 1.1, 3.0, 0.7, "procwarden  watch · status · top\nset · doctor · history · cleanup")
        box(ax, 7.2, 1.1, 2.4, 0.7, "graphify-out/\n(read-only)")
        arrow(ax, 0.2, 4.95, 1.9, 4.6)          # sim forks
        arrow(ax, 1.9, 2.8, 3.2, 3.2)           # launcher -> daemon (REGISTER)
        arrow(ax, 4.7, 4.15, 7.2, 5.05)          # daemon <-> msgq
        arrow(ax, 7.2, 4.7, 4.7, 4.25)
        arrow(ax, 6.2, 3.8, 7.2, 3.95)          # publish -> shm
        arrow(ax, 7.2, 3.6, 6.2, 3.6)
        arrow(ax, 4.7, 3.8, 4.7, 1.8)           # shm read by CLI
        arrow(ax, 3.2, 1.45, 1.9, 2.8, color=GREY)
        ax.text(0.2, 2.4, "fork + execvp\n(PW_SESSION tag)", fontsize=7.5, color=GREY)
        ax.text(5.4, 4.55, "ADMIT / REGISTER / HEARTBEAT / ctl", fontsize=7, color=GREY, ha="center")
        ax.text(5.4, 2.6, "every 1 s the monitor rewrites the table", fontsize=7.5, color=GREY, ha="center")
        pdf.savefig(fig)
        plt.close(fig)

        # ------------------------------------------- 3. flow: monitor loop
        fig, ax = diagram_frame("2 · The monitor loop (1 s) — pure logic, no system calls in the decisions")
        steps = ["snapshot()\nlibproc + mach", "membership\n(seeds, escapees)", "baseline\n(learned range)",
                 "decision\n(40/20/10 bands)", "publish  → shm\nnotify · record"]
        xs = [0.2, 2.15, 4.1, 6.05, 8.0]
        for i, s in enumerate(steps):
            box(ax, xs[i], 3.3, 1.75, 1.0, s, fc=SOFT if i != 3 else "#fdf0e3", ec=ACCENT if i != 3 else RED)
            if i:
                arrow(ax, xs[i - 1] + 1.75, 3.8, xs[i], 3.8)
        arrow(ax, xs[-1] + 1.75, 3.3, xs[0] + 0.87, 3.25, style="-|>", color=GREY)
        ax.text(0.2, 5.1, "enforce=off by default: decisions only log WOULD … until a plan is approved",
                fontsize=9, color=RED)
        ax.text(0.2, 2.5, "hysteresis 3-worse / 10-better+5pts · swap-outs · pressure · budget (3 samples)",
                fontsize=8, color=GREY)
        ax.text(0.2, 2.0, "growth = slope ≥ 2 MB/s, rise ≥ 64 MB, ≥70 % positive, over 30 samples",
                fontsize=8, color=GREY)
        pdf.savefig(fig)
        plt.close(fig)

        # --------------------------------------------- 4. flow: cleanup
        fig, ax = diagram_frame("3 · Cleanup — nothing runs without an approved plan")
        box(ax, 0.3, 4.4, 2.3, 0.8, "planner\n(sessions · ports · caches)", bold=True)
        box(ax, 3.3, 4.4, 2.3, 0.8, "plan + hash\n(sha256 of items)")
        box(ax, 6.3, 4.4, 2.3, 0.8, "procwarden\ncleanup approve <hash>")
        box(ax, 3.3, 2.6, 2.3, 0.8, "re-plan & compare\nidentity hash")
        box(ax, 0.3, 2.6, 2.3, 0.8, "execute\nTERM→CONT→grace→KILL")
        box(ax, 6.3, 2.6, 2.3, 0.8, "caches\ntool command / rm in $HOME")
        box(ax, 3.3, 0.6, 2.3, 0.8, "report\n≈ RAM + disk freed", fc="#e9f7ec", ec=GREEN)
        arrow(ax, 2.6, 4.8, 3.3, 4.8)
        arrow(ax, 5.6, 4.8, 6.3, 4.8)
        arrow(ax, 7.45, 4.4, 4.6, 3.4)
        arrow(ax, 4.45, 3.4, 4.45, 2.6)
        arrow(ax, 4.45, 2.6, 4.45, 1.4)
        arrow(ax, 6.3, 3.0, 3.3, 3.0, color=GREY)
        ax.text(0.3, 1.9, "identity re-check\n(pid, start) before every kill", fontsize=7.5, color=GREY)
        ax.text(6.3, 1.9, "biome: only /opt/homebrew/bin/biome\nserver/LSP, never /System or /usr", fontsize=7.5, color=GREY)
        pdf.savefig(fig)
        plt.close(fig)

        # ---------------------------------------------- 5. flow: install
        fig, ax = diagram_frame("4 · Install on a new environment (and its gate)")
        box(ax, 0.4, 4.4, 2.1, 0.8, "graphify\non PATH ?", bold=True)
        box(ax, 3.4, 4.4, 2.1, 0.8, "plist\nLaunchAgent")
        box(ax, 6.4, 4.4, 2.1, 0.8, "init\n.procwarden/")
        box(ax, 3.4, 2.6, 2.1, 0.8, "checklist\nIDEs · graph · panel")
        box(ax, 0.4, 2.6, 2.1, 0.8, "refuse + fix\ncommands", fc="#fdeaea", ec=RED)
        arrow(ax, 2.5, 4.8, 3.4, 4.8, color=GREEN)
        arrow(ax, 5.5, 4.8, 6.4, 4.8)
        arrow(ax, 6.4, 4.4, 4.45, 3.4, color=GREY)
        arrow(ax, 4.45, 3.4, 4.45, 2.6)
        arrow(ax, 1.45, 4.4, 1.45, 3.4, color=RED)
        ax.text(2.5, 3.6, "missing →", fontsize=8, color=RED, ha="center")
        ax.text(4.45, 1.9, "then: procwarden run -- <agent>", fontsize=8.5, color=GREEN, ha="center")
        pdf.savefig(fig)
        plt.close(fig)

        # ------------------------------------------- 6. terminal layouts
        pdf.savefig(terminal_figure("procwarden status", STATUS,
                                    "one line: band colour + mode + used/swap/cache + % of RAM"))
        pdf.savefig(terminal_figure("procwarden watch  (live data)", WATCH,
                                    "RAM = percent + bar + number + 120 s chart; swap, cache beside it"))
        pdf.savefig(terminal_figure("procwarden history", HISTORY,
                                    "what the baselines learned, with the chart"))
        pdf.savefig(terminal_figure("procwarden settings", SETTINGS,
                                    "cool theme (cyan/yellow) - the configuration look"))
        pdf.savefig(terminal_figure("procwarden doctor", DOCTOR,
                                    "11 checks, each with the command that fixes it; exit 1 on failure"))

        # ---------------------------------------------------- 7. efficiency
        fig, ax = plt.subplots(figsize=(10, 4.6))
        ax.set_title("Efficiency — the numbers", fontsize=11, weight="bold", color=ACCENT)
        labels = ["daemon RSS\n(idle)", "daemon RSS\n(tracking)", "JSON line\nfull", "JSON line\n--no-procs"]
        values = [4.1, 4.2, 56910, 715]
        colors = [GREEN, GREEN, AMBER, GREEN]
        bars = ax.bar(range(4), values, color=colors, width=0.55)
        ax.set_yscale("log")
        ax.set_xticks(range(4))
        ax.set_xticklabels(labels, fontsize=8)
        for b, v in zip(bars, values):
            ax.text(b.get_x() + b.get_width() / 2, v * 1.15, f"{v:,.0f}", ha="center", fontsize=8)
        ax.set_ylabel("bytes (log scale)", fontsize=8)
        ax.grid(axis="y", alpha=0.3)
        ax.text(0, -0.2, "the daemon is ~4 MB; the lean IDE stream is 715 B (about 1/80th of the full one)",
                transform=ax.transAxes, fontsize=8.5, color=GREY)
        fig.tight_layout()
        pdf.savefig(fig)
        plt.close(fig)

        # ------------------------------------------------------ 8. verdict
        fig = plt.figure(figsize=(10, 6.4))
        ax = fig.add_axes([0.06, 0.05, 0.88, 0.9])
        ax.axis("off")
        ax.set_title("Ready to publish?", fontsize=14, weight="bold", color=ACCENT, loc="left")
        rows = [
            ("C++ core, CLI, daemon, simulator", "READY", "89 tests / 493 assertions, 23 scenarios, 4 presets build (-Werror)"),
            ("CI on production and ProcWarden", "READY", "green on every recent push"),
            ("Install on a fresh environment", "READY", "verified below; graphify prerequisite enforced"),
            ("Terminal UI (no IDE extension)", "READY", "watch / top / settings / doctor / history"),
            ("IDE extension", "OUT OF SCOPE", "brief §12; contract ready in docs/PROTOCOL.md §8"),
            ("Brief target numbers (14.2 GB / 3.8 GB)", "NEEDS 16 GB MAC", "this machine idles at 11.7 GB used; see the private evaluation notes"),
            ("ASan / TSan runtime gates", "BLOCKED (toolchain)", "DEV-002; ubsan is the running gate"),
        ]
        ax.text(0.02, 0.88, "What", fontsize=9, weight="bold", color=GREY)
        ax.text(0.56, 0.88, "Status", fontsize=9, weight="bold", color=GREY)
        ax.text(0.73, 0.88, "Note", fontsize=9, weight="bold", color=GREY)
        y = 0.80
        for name, status, note in rows:
            c = {"READY": GREEN, "OUT OF SCOPE": GREY, "NEEDS 16 GB MAC": AMBER, "BLOCKED (toolchain)": AMBER}[status]
            ax.text(0.02, y, name, fontsize=9.5, va="center")
            ax.text(0.56, y, status, fontsize=9.5, va="center", weight="bold", color=c)
            ax.text(0.73, y, note, fontsize=8, va="center", color=GREY)
            y -= 0.115
        ax.text(0.02, 0.04, "Verdict: ready to publish as the C++ core + CLI + daemon; publish the brief's numbers from a 16 GB Mac.",
                fontsize=10.5, weight="bold", color=ACCENT)
        pdf.savefig(fig)
        plt.close(fig)

        # -------------------------------------------------- 9. install text
        fig = plt.figure(figsize=(9.2, 6.8))
        ax = fig.add_axes([0, 0, 1, 1])
        ax.axis("off")
        txt = (
            "INSTALL ON A NEW ENVIRONMENT - verified on a throw-away $HOME (exit codes real)\n\n"
            "  $ procwarden init --storage local            -> rc 0\n"
            "      creates .procwarden/{settings,sessions,cleanup-rules.json,history}\n"
            "      and appends '.procwarden/' to .gitignore\n\n"
            "  $ procwarden install --no-start --no-init    -> rc 0\n"
            "      checklist: [x] graphify library  [x] IDEs  [ ] project graph\n\n"
            "  $ procwarden install   (PATH without graphify)  -> rc 1\n"
            "      'graphify must be installed first'  + the two commands that fix it\n\n"
            "  $ procwarden doctor                        -> daemon/queue/table/config/history/\n"
            "                                              disk/LaunchAgent, each with a fix hint\n\n"
            "  $ procwarden run -- <your-agent>           -> ADMIT -> REGISTER -> track\n\n"
            "  first-run order:  init -> install -> run -- <agent> -> watch\n"
        )
        ax.text(0.05, 0.96, txt, fontsize=9.5, family="monospace", va="top", linespacing=1.5)
        pdf.savefig(fig)
        plt.close(fig)

    print(f"wrote {out}")


if __name__ == "__main__":
    main()
