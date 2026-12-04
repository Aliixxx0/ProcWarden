# ProcWarden

[![ci](https://github.com/Aliixxx0/ProcWarden/actions/workflows/ci.yml/badge.svg)](https://github.com/Aliixxx0/ProcWarden/actions/workflows/ci.yml)

**A memory warden for AI coding sessions on macOS.**

ProcWarden watches the work that coding sessions leave behind: OpenCode agents
(Plan, Build, Test, Review lanes), `npm` / `pnpm` / `bun` dev servers, app
simulations and Biome. It reports **physical RAM, swap, process count and cached
files** per session, compares them with a **learned normal range**, and clears
leftovers and package caches **only after you approve a cleanup plan**.

It is also our **ICS433 Operating Systems lab project (KFUPM)**: the C++ core is
built on the mechanisms from Labs 3–6 — `fork`/`exec`/`waitpid`, pthreads,
signals and pipes, and System V message queues and shared memory. `std::thread`,
`std::mutex`, sockets and third-party libraries are not used in the core.

> **New here — human or agent?** Start with
> [`docs/CONTEXT.md`](docs/CONTEXT.md): phase status, the exact build/verify
> commands, the macOS traps that already cost time, and the open work. It is
> committed on purpose so every teammate's checkout carries the same state —
> update it in the same commit as your change.

---

## Install

**Homebrew** (builds the `release` preset from source, no bottle):

```sh
brew tap Aliixxx0/procwarden
brew install procwarden
```

or download a **prebuilt release** tarball from
[GitHub Releases](https://github.com/Aliixxx0/ProcWarden/releases) (arm64 macOS).

Check the version once it is on your `PATH`:

```sh
procwarden --version    # e.g. "ProcWarden 0.2.0"
```

The current release is **v0.2.0**.

---

## Build

```sh
cmake --preset release          # or: debug, ubsan, tsan
cmake --build --preset release
./build/release/bin/pw-tests    # unit tests (doctest), incl. tests/unit/lab_check.cpp
bash tests/scenarios/run_all.sh # scenario tests (26 scripts, ~8 min)
```

Binaries land in `build/<preset>/bin/`:

| Binary | Role |
|---|---|
| `procwardend` | daemon: sampling, membership, baselines, decisions, enforcement, cleanup |
| `procwarden` | CLI: `install`, `init`, `run`, `watch`, `status`, `top`, `ctl`, `discover`, `cleanup`, `set`, `settings`, `doctor`, `history`, `setup`, `uninstall` |
| `pw-sim` | workload simulator (app / agent / devserver / watcher / demo; `--escape-count N`) |
| `pw-tests` | unit tests |
| `pw-eval` | evaluation report over `procwardend --record` output |

---

## Quick start

```sh
# 1. daemon as a launchd user agent + editor panel + .procwarden/ in this project.
#    install auto-installs graphify (or updates it in place), then asks whether
#    to run on every session or only specific agents.
./build/release/bin/procwarden install
./build/release/bin/procwarden init --storage local

# 1b. (the same first-run choice, re-runnable any time)
./build/release/bin/procwarden setup --mode every       # auto-wrap agent commands
./build/release/bin/procwarden setup --mode specific    # instructions to paste into
                                                        #   each agent's config (Claude
                                                        #   Code, Codex, OpenCode)

# 2. run a coding session through the launcher (only tracked work is acted on)
./build/release/bin/procwarden run --phase Test -- npm test

# 3. watch it
./build/release/bin/procwarden status          # one line
./build/release/bin/procwarden watch           # live dashboard
./build/release/bin/procwarden watch --json    # JSON lines for the IDE
./build/release/bin/procwarden top             # ncurses view

# 4. clean up - plan first, approve with the plan hash
./build/release/bin/procwarden cleanup plan --ram-only
./build/release/bin/procwarden cleanup plan --disk-only      # stray Biome servers + caches
./build/release/bin/procwarden cleanup approve <hash>        # (alias: apply)

# 5. manual control
./build/release/bin/procwarden ctl pause 3
./build/release/bin/procwarden ctl resume 3
./build/release/bin/procwarden ctl kill 3 --confirm
./build/release/bin/procwarden ctl renice 3 --nice 10
./build/release/bin/procwarden uninstall       # reverses install

# 6. adopt a session that was already running (consent-only, two steps)
./build/release/bin/procwarden discover                 # list candidates, read-only
./build/release/bin/procwarden ctl adopt --id s-… --pid N --path DIR
```

Useful `run` options: `--session NAME`, `--budget 2G`,
`--on-detach stop|keep|stop-after=10m`, `--pausable`, `--wait 600|forever`,
`--no-daemon`.

---

## Settings, and the two terminal looks

Everything that changes behaviour lives behind two commands with plain-language
output:

```sh
procwarden settings            # what is configured, and what each thing does
procwarden settings --json     # the same, machine-readable
procwarden doctor              # check everything, with the fix for each failure
procwarden history --days 7    # what the baselines learned, with a chart

procwarden set ram 8G          # capacity used for percentages and bands
procwarden set ram auto        # (default) read it from the machine: hw.memsize
procwarden set agents 3        # how many sessions may run at the same time (1-64)
procwarden set errors verbose  # quiet | normal | verbose - how much gets logged
procwarden set policy enforce  # observe (default) = it only logs; enforce = it may act
procwarden set alerts quiet    # quiet | balanced | proactive - how chatty the reminders are
procwarden set range 5-9       # normal range in GB (or `auto` to learn it again)
procwarden set idle 120        # seconds of quiet before a lane counts as idle
procwarden set notify on       # macOS notification when the band worsens or it acts
procwarden set cleanup always-ask   # the only allowed value: cleanup always asks
procwarden set sample 500           # how often the daemon samples, in ms (200-60000)
procwarden set growth 4.5           # what counts as a growing session, MB/s (0.1-1000)
procwarden set grace 10             # SIGTERM before SIGKILL, in seconds (1-3600)
procwarden set budget-cap 20        # the most of RAM a budget may claim, in percent
procwarden set band-worse 3         # samples a band must stay worse before it drops (1-100)
procwarden set band-better 10       # samples before a band recovers, plus the margin (1-100)
procwarden set ratio 2              # "N times usual" before the panel says so (1.0-10.0)
procwarden set ratio-hold 30        # seconds the ratio must stay high before it counts (1-600)
procwarden set swapout 5/10         # 5 swap-out samples inside a 10-sample window (each 1-20)
procwarden set baseline-days 14     # how far back the normal range looks (1-365)
```

`set` validates first (a bad value exits 2 with a readable message), writes
`~/.procwarden/config.json` atomically, then reloads a running daemon. The RAM
capacity is **auto-detected by default** and only overridden when you say so;
the panel always shows which of the two you are on.

`settings`, `doctor` and `history` only read; `set` is the only writer, and it
refuses anything it cannot validate — including `cleanup off`, which is the one
setting that may never be turned off. For scripts there is
`procwarden watch --json --once` (one line, then exit, with a `schema` field),
`procwarden watch --json --no-procs` (the same stream without the ~100 KB of
process rows — the `procs` key is still there, just empty) and
`procwarden cleanup plan --json`.

**Two looks, deliberately different** — cool for configuration, band-coloured
for live data:

* `procwarden settings` / `set` → cyan headers, yellow values, dim notes.
* `watch`, `status`, `top` → the band's colour (green → red), RAM shown as
  **percent + bar + number + a 120-second chart**, with swap and cache beside it.
* Colour follows the terminal: on for a TTY, off when piped, `NO_COLOR` in the
  environment disables it, and `--color=always|never|auto` overrides it
  (`--color=always` is what the IDE terminal and the tests use).

`procwarden top` is the interactive view:

| Key | Action |
|---|---|
| `↑` `↓` | select a session (it starts pre-selected) |
| `p` / `r` | pause / resume it |
| `x` | terminate it — asks **"Are you sure?"** first |
| `X` | force-terminate it, no question (shortcut) |
| `q` | quit the dashboard |
| `Q` | force-quit, skips a pending confirmation (shortcut) |
| `Esc` `Esc` | quit, but asks **"Are you sure?"** first |

## First run: every session vs specific agents

`install` finishes by asking how you want sessions tracked (the same question
lives in `procwarden setup`, which you can re-run any time):

* **`setup --mode every`** — writes `~/.procwarden/wrap.sh` and sources it from
  `~/.zshrc` and `~/.bashrc`. From then on, `claude`, `codex` and `opencode`
  launches run through `procwarden run` automatically, so every session is
  tracked with no extra typing.
* **`setup --mode specific --agents claude,codex`** — prints an instruction
  block to paste into each agent's config (`CLAUDE.md` for Claude Code,
  `AGENTS.md` for Codex/OpenCode) telling the model to wrap its commands with
  `procwarden run -- …`. `--write` writes it into the project files for you.

`--agents a,b,c` picks the agents for either mode. The generated instructions
include an honest platform note: ProcWarden is a macOS tool (launchd, libproc,
System V IPC), so on Windows run the agent in WSL and SSH to the Mac — there is
no native Windows build.

`install` handles **graphify** for you: it installs the library when it is
missing and updates it in place (`pip install --upgrade`) when it is already
there — never reinstalling over a working copy. `--skip-graphify` restores the
old "require but never touch" behaviour (it refuses, printing the fix commands).
The panel reads `graphify-out/GRAPH_REPORT.md` for the project name and module
count.

**Disk cleanup** clears two things, both gated and reported with the space they
freed: stray Biome daemons (exactly `/opt/homebrew/bin/biome` running as a
`__run_server` or `lsp-proxy`, never anything under `/System` or `/usr` — your
real editor LSPs are safe) and package caches inside `$HOME`. Stray-Biome
cleanup only appears when `cleanup.include` lists `biome` in
`.procwarden/cleanup-rules.json`.

---

## `.procwarden/` — local or shared

```
.procwarden/settings.json       watch rules, normal range, alerts, enforce
.procwarden/sessions.json       the sessions you chose to watch (consent list)
.procwarden/cleanup-rules.json  phase patterns, cache locations, "never touch"
.procwarden/history/            JSONL samples, 10 s apart, kept 30 days
```

* `--storage local` (default): the whole folder is in `.gitignore`.
* `--storage shared`: only `.procwarden/history/` is ignored, so the team shares
  rules while each machine keeps its own data.

**Privacy: everything stays on your Mac.** There is no account, no telemetry and
no network call — the daemon talks to the CLI over a System V message queue and
a shared-memory segment, and the log is one local file
(`~/.procwarden/warden.log`).

**graphify-out/** is read-only for ProcWarden: if the folder exists,
`GRAPH_REPORT.md` is only used to show the project name and module count in the
panel. Nothing is ever written there.

---

## Safety rules (the ones you can be graded on)

1. Only **registered** work is signalled; unmanaged processes are listed for
   information only.
2. Identity is always **(pid, start time)** — re-read before every `kill()`.
3. Only the **launcher** reaps the workload root; the daemon never `waitpid()`s
   a workload process.
4. `SIGSTOP` is reported as "growth stopped", never as freed memory.
5. Nothing is stopped or deleted without an **approved cleanup plan** — the
   approval is a token bound to the plan hash, and a changed plan rejects it.
6. **Observe mode is the default.** Automatic action needs `enforce=true` plus
   the two-signal rule (RED band **and** kernel pressure ≥ warning **and** a
   registered session over its budget), one victim, then five samples.
7. Never another uid, PID 1, or ProcWarden's own processes.

Full contract: [`docs/PROTOCOL.md`](docs/PROTOCOL.md).

---

## Lab mapping

| Lab | Mechanisms | Where |
|---|---|---|
| 3 · Processes | `fork`, `execvp`, `waitpid`, `setsid`, orphans, pid reuse | launcher, `pw-sim` workers, membership |
| 4 · Threads | `pthread_create`/`join`, context struct through `void*` | daemon monitor / command / enforcer threads, sim leak threads |
| 5 · Signals & pipes | `signal()`, `SIGUSR1`, `pause`, `kill(-pgid)`, `pipe` + `fork` | enforcer, launcher forwarding, exec-error pipe, JSON stream, simulator control |
| 6 · shm + queues | `shmget`/`shmat`, `msgget`/`msgsnd`/`msgrcv`, `mtype` priority | command channel, live status table |

---

## Tests and evaluation

* `pw-tests` — unit tests for samplers, membership, baselines, decision engine,
  cleanup planner, config/IPC contracts, gitignore editing, and
  `tests/unit/lab_check.cpp` (one case per lab mechanism: Lab 3
  `fork`/`execvp`/`waitpid` decoding and exec-failure detection through a pipe,
  Lab 4 threads, Lab 5 pipes/signals, Lab 6 queues/shm plus the measured
  `msg_qbytes` and `shmmax`). 97 test cases / 528 assertions on the `production`
  branch, more once the default branch's extra growth/additional tests are
  merged in.
* `tests/scenarios/*.sh` — 26 end-to-end scripts: terminal close (SIGHUP),
  launcher `SIGKILL` → `OWNER_LOST`, daemon restart, `setsid` escape, pid reuse,
  unmanaged/identity guard, admission queue + timeouts, observe vs. enforce,
  stale-hash cleanup rejection, launcher signals (exec failure, group stop), the
  scaled demo, the leak-rate evaluation, the escape-share metric
  (`--escape-count`), the lean `watch --json --no-procs` payload, disk cleanup
  (stray Biome + caches), session discovery/adoption, first-run setup
  (every session vs specific agents + graphify auto-install/update), the
  auto-wrap end-to-end (a fake agent launched through the wrapper is tracked by
  the daemon), and the opt-in `brew install` smoke (`PW_TEST_BREW_INSTALL=1`).
* `tests/scenarios/fullscale_demo.sh` — **opt-in, run by hand** (it takes the
  machine for a minute and it thrashes): the brief's `pw-sim demo --scale 1.0`,
  13.4 GB of dirty pages held for 40 s while the kernel's free / active /
  inactive / compressor buckets are traced. `PW_FULLSCALE_SCALE=1.2` pushes past
  physical RAM; the private evaluation notes have the measured numbers. The scheduled
  `.github/workflows/fullscale.yml` runs it weekly (or from the Actions tab,
  since schedules only fire from the default branch) at
  `PW_FULLSCALE_SCALE=0.4`, because CI runners have 7 GB — use `1.0` on a
  16 GB Mac.
* `procwardend --record eval.csv` + `pw-eval --rates 10,50,100` produce the
  evaluation notes (private, not in this repo) — false/missed triggers of the
  percentage rule and the combined rule against kernel ground truth, plus
  overshoot per leak rate and the escape share.

Differences between this brief and what macOS actually does are recorded in
the deviations notes (private, not in this repo); the phase-by-phase brief is
[`docs/PROCWARDEN_CPP_PHASES.md`](docs/PROCWARDEN_CPP_PHASES.md); the machine
contracts are [`docs/PROTOCOL.md`](docs/PROTOCOL.md); and the hand-off state
every teammate should read first is [`docs/CONTEXT.md`](docs/CONTEXT.md). The
flow diagrams, terminal layouts, efficiency numbers, publication verdict and
verified install sequence are in the generated report
[`docs/ProcWarden_Report.pdf`](docs/ProcWarden_Report.pdf) (regenerate with
`python3 tools/report_pdf.py`, which needs matplotlib — the anaconda Python).

---

## Repository

```
CMakeLists.txt  CMakePresets.json
include/pw/     os/ core/ ipc/ + config, result, log
src/            os/ core/ ipc/ common/ daemon/ cli/ sim/
tests/unit/     *.cpp          tests/scenarios/*.sh
tools/eval.cpp  tools/report_pdf.py   docs/          third_party/ (json.hpp, doctest.h)
legacy/c11/     the superseded C prototype - not built, kept for history
```
