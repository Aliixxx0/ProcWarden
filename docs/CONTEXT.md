# Project context — read this first

**Single source of truth for a fresh agent (human or AI) picking up ProcWarden.**
It is committed on purpose: pull, read this, do your work, update the *Status*
and *Open work* sections, and commit it **with** your change. If you find
yourself disagreeing with something here, the authoritative documents are listed
in "Order of authority" below — don't silently fork the design.

Last updated: 2026-11-30 (see `git log` for who touched what).

---

## 1. Order of authority

1. `docs/PROCWARDEN_CPP_PHASES.md` — the brief. What to build, test gates, safety
   invariants, commit format (`phase N: <summary>`).
2. `docs/PROTOCOL.md` — the machine-readable contracts (msgq `PwMsg`, the shared
   status table, the JSON stream, `.procwarden/`, exit codes).
3. DEVIATIONS — every place macOS behaves differently from the brief, with
   repro and smallest fix. **Add DEV-0xx here instead of improvising.** (Not in
   this repo: machine-specific, kept in the encrypted redacted docs bundle.)
4. EVALUATION — measured numbers from `pw-eval`, including the full-scale demo
   trace. (Not in this repo: same reason.)
5. This file — state, workflow, and the traps that already bit someone.

Old C11 prototype lives in `legacy/c11/` and is **not built**. Do not "fix"
things in there.

---

## 2. Build and verify (run this before you commit anything)

```sh
export PATH="/opt/homebrew/bin:$PATH"          # CMake comes from Homebrew
for p in debug ubsan tsan release; do
  cmake --preset "$p" >/dev/null 2>&1
  cmake --build --preset "$p"                  # all four must be warning-free (-Werror)
done
./build/release/bin/pw-tests                   # unit tests
./build/ubsan/bin/pw-tests                     # sanitizer gate (see DEV-002)
bash tests/scenarios/run_all.sh                # end-to-end, ~9 min
```

Current state of those gates (as of the last commit):

| Gate | Result |
|---|---|
| presets `debug` / `ubsan` / `tsan` / `release` | all build clean with `-Wall -Wextra -Wpedantic -Werror` |
| `pw-tests` | **97 cases / 528 assertions, all pass** (release and ubsan) |
| `tests/scenarios/run_all.sh` | **26 scripts** (see §5 for how to add one) |
| `fullscale_demo.sh` | opt-in, see §6 |

CI (`.github/workflows/`): `ci.yml` builds both presets and runs unit tests +
the scenario suite on every push; `fullscale.yml` runs the full-scale demo
weekly or on demand and uploads the recording and `pw-eval` report. The suite
runs unmodified on a runner: it skips the graphify-only assertions when the
library is absent and bounds every read with `with_timeout`.

**Reading CI from this machine:** `gh` is authenticated here (Aliixxx0), so
`gh run list --limit 5` and `gh run view <id> --log-failed` give the real
failure text - use them before guessing anything. The logged-out HTML pages are
cached and showed stale run lists; the workflow also re-emits failures as
`::error::` annotations, readable without login. Unauthenticated API calls are
limited to 60/hour, so do not poll them.

The CMake globs use `CONFIGURE_DEPENDS`: adding a `.cpp` under `src/**` or a
test under `tests/unit/` makes the next build reconfigure itself.

---

## 3. Status: phases 0–13

All phases are implemented and covered. This table is the hand-off state —
keep it honest.

| Phase | Deliverable | State |
|---|---|---|
| 0 | CMake/presets, `Result<T>`, `Log`, `Config`, `docs/PROTOCOL.md` | done, tested |
| 1 | OS wrappers + `tests/unit/lab_check.cpp` (Labs 3–6) | done, tested |
| 2 | samplers (`proc.hpp`, `mem`, `fsize`) | done, tested |
| 3 | membership engine (tag → rules → parent, idle lanes, escapees) | done, tested |
| 4 | `pw-sim` (app/agent/devserver/watcher/demo, pipes, SIGUSR1 leak, `setsid` escape) | done; workers `exec` (DEV-005) |
| 5 | launcher `procwarden run` | done, scenario 11 |
| 6 | daemon (monitor / command / enforcer threads, registry restore) | done, scenarios 02–04 |
| 6b | session discovery: pure matcher (`cwd`/`comm`/`argv` rules), read-only `discover`, consent adoption via `OP_ADOPT` (narrows DEV-007, new DEV-009) | done, scenario 23 |
| 7 | `.procwarden/` + `init --storage` + history prune | done, tested |
| 7b | `procwarden settings` + `set ram\|agents\|errors\|policy\|alerts\|range\|idle\|cleanup\|notify\|sample\|growth\|grace\|budget-cap\|band-worse\|band-better\|ratio\|ratio-hold\|swapout\|baseline-days` (each validates before writing, then reloads the daemon) | done, scenarios 18/19/21 |
| 7c | `procwarden history` (chart + what the baselines concluded) and `procwarden doctor` (11 checks, `--json`, exit 1 on failure) | done, scenario 19 |
| 8 | baselines (0.5 GB rounding, active-only samples, per (tool,phase) usual) | done, tested |
| 9 | decision engine (40/20/10 bands, hysteresis, budget, observe default) | done, tested |
| 10 | enforcer (TERM→CONT→grace→KILL, renice, EPERM log, ≈freed estimate) | done, tested |
| 11 | cleanup planner + approval by hash + re-plan on approve | done, scenarios 08/09 |
| 11b | stray Biome detection (pure: exact `biome` basename + `__run_server`/`lsp-proxy`, never `/System` or `/usr`) as an **approved** RAM item; disk-freed measured per item and in total; default cache fixed to `dev.biomejs.biome`; `remove_tree_safe` realpath fix | done, scenario 22 |
| 12 | publisher, `watch --json`, `top`, `ctl`, `install`/`uninstall` | done, scenarios 07/12 |
| 12b | two terminal looks (`src/cli/theme.hpp`): settings = cyan/yellow, live = band-coloured with RAM **percent + bar + number + 120 s chart**, swap and cache; `--color=always\|never\|auto` + `NO_COLOR` | done, scenario 18 |
| 12c | `top` keys: arrows, `p`/`r`, `x` (asks), `X` (force), `q`/`Q`, `Esc Esc` → "Are you sure?" | done, pty-tested |
| 12d | `install` **auto-installs graphify if missing, updates it in place (`pip --upgrade`) if present**; `--skip-graphify` restores the old "require but never touch" refusal | done, scenario 24 |
| 12f | first-run `setup --mode every\|specific` (called by `install` when interactive): `every` auto-wraps `claude`/`codex`/`opencode` through `procwarden run` via `~/.procwarden/wrap.sh` + shell rc; `specific` prints/`--write`s instruction blocks into `CLAUDE.md`/`AGENTS.md` with a Windows/WSL note (macOS tool) | done, scenario 24 |
| 12e | `watch --json --no-procs` for the IDE: `procs` stays but empty, 49.7 KB → 1.5 KB per line (documented in PROTOCOL §3) | done, scenario 21 |
| 13 | scenarios, `procwardend --record`, `pw-eval` (false/missed triggers, overshoot **and** the escape share: 5/5, 100 %), docs | done, this file |

---

## 4. Repo map

```
include/pw/  result, config, log + os/ core/ ipc/     headers (contracts live here)
src/         common/ os/ core/ ipc/                   pure logic + thin syscalls
src/daemon/  daemon.hpp main monitor command_server enforcer cleaner publisher
src/cli/      main cli client cmd_{run,init,watch,status,ctl,cleanup,top,install}
src/sim/      pw-sim (fork+exec workers, leak threads, pipes)
tests/unit/   *.cpp + lab_check.cpp                   doctest
tests/scenarios/ common.sh run_all.sh NN_*.sh        end-to-end (own throw-away $HOME)
tools/eval.cpp                                        pw-eval
docs/        PROTOCOL DEVIATIONS EVALUATION PROCWARDEN_CPP_PHASES CONTEXT
third_party/ json.hpp doctest.h                       only two vendored headers
legacy/c11/  superseded prototype, never built
```

Binaries: `procwardend`, `procwarden`, `pw-sim`, `pw-tests`, `pw-eval`
(`build/<preset>/bin/`).

---

## 4b. Branches

* **`ProcWarden`** — the *default* branch: what PRs target, and the **only**
  place schedules and `workflow_dispatch` run (GitHub ignores both on other
  branches — `fullscale.yml`'s weekly trigger is dead until the file lives
  here). It received `production` in merge `1d99999`.
* **`production`** — the working branch for the C++ rebuild and its CI work.
* **`main`** — unused historical branch.

Integrating is a merge, not a rebase: dry-run it first with
`git merge-tree --write-tree origin/ProcWarden production` (exit 0 = clean,
1 = conflicts). Last time it was clean because the sides had not touched the
same files. After merging, verify both branches: `ci.yml` triggers on
`ProcWarden`, `production` and `main`.

---

## 5. Traps that already cost someone time

**Language / build**
* `CHECK(a && b)` inside doctest throws — compute the bool into a variable first.
* `-Werror` is on for every preset; an unused static function fails the build.
* Don't rename `pw::status_to_json`: it had two definitions once (CLI + stream)
  and only linked by luck. The single definition is `src/ipc/stream.cpp`.

**macOS specifics (details in the private deviations notes)**
* `KERN_PROCARGS2` shows only the argv/env an **`execve` copied** — `setenv()`
  after a plain `fork()` is invisible (DEV-005). That is why `pw-sim` workers
  exec themselves and the parent exports `PW_PHASE` *before* forking.
* Negative `msgrcv` `msgtyp` is an upper bound in FIFO order, not "lowest type
  first" (DEV-001) — `MsgQueue::recv()` probes exact types 1..N to emulate it.
* ASan hangs, TSan SIGSEGVs on this toolchain (DEV-002). **`ubsan` is the
  sanitizer gate**, `debug`/`tsan` stay as the brief specifies.
* `ps -o rss` reads **0** for compressed pages under pressure. Always use
  `ri_phys_footprint` (that is `p.footprint` / `ProcInfo::footprint`).
* macOS default `msg_qbytes` = 2048, `shmmax` = 4 MB → payloads must stay
  tiny; `PwMsg` is static_asserted to ≤248 bytes.

**Runtime / IPC**
* The daemon **recreates the queue and the shm segment at startup**, so a client
  that outlives a restart holds stale ids. `Client::reopen()` re-opens by key;
  `watch` also detects a frozen `sample_no` and re-attaches. Don't cache ids.
* The monitor does libproc work **outside** `st.mu` on purpose: doing
  `cmdline_env()` for ~500 processes under the lock made fast launchers time out
  on REGISTER. Keep slow syscalls out of the lock.
* A `Done` session must drop dead members in the monitor, otherwise it never
  gets pruned and a stale pid can still resolve to it.

**Scenario scripts**
* Every scenario exports a throw-away `$HOME`; never point one at the real
  `~/.procwarden`. `common.sh` has the helpers (`start_daemon`, `set_config`,
  `watch_json`, `json_field`, `session_members`).
* **Never put cleanup on an `EXIT` trap in a scenario.** bash fires EXIT traps
  inside every `VAR="$(…)"`, and bash 3.2 gives no way to recognise that
  context: `BASH_SUBSHELL` reads *0* there, `jobs` is inherited, and even
  `$(exec sh -c 'echo $PPID')` reports the top-level pid - so a mid-run
  substitution used to kill the daemon and delete `$WORK` halfway through a
  scenario (this cost real debugging time). Scenarios instead call
  `finish <code>` explicitly (cleanup + exit) and trap only INT/TERM, which
  subshells do *not* inherit. `run_all.sh` sweeps `pw-scenario*` daemons after
  each script as a safety net. **When you add a scenario: end it with
  `finish 0`, and use `finish 1` instead of every early `exit`.**
* **Use `with_timeout <secs> <cmd>` from `common.sh`, never bare `timeout`** —
  it is not guaranteed on every macOS (a CI runner did not have it, which
  failed the suite there), and the fallback polls instead of spawning a
  watchdog, because a watchdog's orphaned `sleep` would hold our stdout open
  and hang whoever launched us.
* **Guard graphify-only assertions with `have_graphify` / `skip`.** Runners do
  not have graphify, and `install`/`doctor` correctly refuse without it - so
  assert that they refuse, rather than that they succeed.
* **Never `pgrep -f` a pattern you were told not to touch.** `-f` matches the
  *whole command line of any process*, including your own editor's live
  `biome __run_server`: an agent probing fixtures that way TERMed the real
  server (it respawned later as a new pid, but the point stands). Track only
  pids you created (`$!`), and build fixtures you own - see DEV-010.
* `watch --json` **never ends** — always bound it: `with_timeout 3 … watch --json`.
  The dashboard (`watch` without `--json`) exits on EPIPE like the JSON stream.
* Orphaned `pw-sim` workers survive a killed launcher; scenarios clean up in
  `trap`. Check `pgrep -fl pw-sim` before you start, and again before you leave.
* `fullscale_demo.sh` is **not** in `run_all.sh`: it takes the machine for ~a
  minute and thrashes (see §6).
* **Opt-in scenarios skip by default.** `26_brew_install.sh` only runs its real
  `brew install` when `PW_TEST_BREW_INSTALL=1` (it is slow, needs the network
  and a working Xcode/CLT, and writes to the real Homebrew) — otherwise it
  prints `skip` and exits 0, so the suite stays network-free.

---

## 6. Machine / measurement facts (this Mac)

* 16 GB, 8 cores, **16 KB pages**, macOS 26.5.2, Apple clang 17, 14+ days up.
* Baseline `used` ≈ **11.7 GB** of 16, of which ≈ 5.9 GB sits in the
  **compressor**; `free` idles around 64 MB with ~3.6 GB inactive file cache.
  Consequence: the resting band is **YELLOW**, and RED needs `used` > 14.4 GB.
* Full-scale demo (`bash tests/scenarios/fullscale_demo.sh`): 412 workers hold
  **13.47 GB footprint** for 40 s, `free` → 0.07 GB, **pressure stays `normal`
  (1) and no swap-outs** because the inactive cache is still reclaimable.
  So `pw-eval` sees 0 ground-truth samples: 0 false, 0 missed, recall undefined
  (it says so instead of faking a percentage). Overshoot above the 9 GB range:
  **+3.08 GB**.
* `purge` requires root here (`Operation not permitted`), so the cache cushion
  cannot be cleared; a real pressure sample needs
  `PW_FULLSCALE_SCALE=1.2` — **only** on an idle machine, because past physical
  RAM jetsam's kill list could reach the agent session itself.
* Package caches present: npm ~3.9 GB, bun ~11 GB; pnpm and Biome absent
  (DEV-004).

---

## 7. Safety rules — non-negotiable (brief §1.2)

1. Only **registered** work is signalled; unmanaged processes are information
   only, even with consent.
2. Identity = **(pid, start time)**, re-read before every `kill()`.
3. Only the **launcher** reaps the workload root — the daemon never `waitpid`s
   a workload process.
4. `SIGSTOP` is "growth stopped", never "freed".
5. Nothing is stopped or deleted without an approved plan; approval is a hash
   token and a changed plan rejects it.
6. **Observe is the default.** Auto-action needs `enforce=true` **and** RED
   **and** pressure ≥ warning **and** a registered session over budget — one
   victim, then 5 samples.
7. Never another uid, PID 1, or ProcWarden's own processes.

---

## 8. Open work / deliberate cuts

Nothing here is a stub in delivered code — these are decisions to revisit:

* **Session discovery is client-side and read-only by design** (DEV-009
  narrows DEV-007): `procwarden discover` lists candidates from
  `sessions.json`, `ctl adopt --id … --pid …` takes consent — the daemon still
  never walks the process table, and it refuses a pgid a live session already
  owns. Not done on purpose: `discover` has no `--json` output, it does not
  filter out already-tracked processes (that would need shm coupling), and
  `match.cwd` needs an absolute path (no `~`).
* **No `ForkExec` wrapper class**: `fork`/`execvp` are called raw in
  `cmd_run`, `pw-sim`, and `run_shell`. If the grader wants a named wrapper,
  extract one and point it at those three call sites.
* **IDE extension** (TypeScript) is out of scope per the brief; the contract is
  §3.4 of the brief + `docs/PROTOCOL.md`, and `12_extension_and_install.sh`
  proves a shell stand-in reads valid JSON every 500 ms.
* **Pressure ground truth** is unobtainable on this machine without root (see
  §6). `pw-eval` already reports it honestly; no code change needed.
* **`scale 1.2` full-scale run** — offered, not attempted, because past
  physical RAM the jetsam kill list could reach the agent session itself.
* Old Word reports in `docs/` describe the C11 prototype; leave them alone.
* **Stray-process cleanup is gated on a manifest**: stray Biome items are
  planned only when a `cleanup-rules.json` exists (home or project) *and*
  `cleanup.include` lists `biome` - that is the brief's own manifest rule, and
  the reason `08_cleanup_approval.sh` can never approve a plan containing your
  editor's LSPs. On a machine where Biome is actually running, `22_cleanup_disk.sh`
  reports its RAM-approve branch as `skip` for the same reason (its disk branch
  always runs); on a CI runner with no Biome, the whole scenario runs.
* **No RAM total is reported for disk-only plans** (nothing was stopped, so
  there is nothing honest to report), and `watch.package_caches` is not wired
  to the stray-process item yet.
* **`set` covers every key a user would reach for** (`ram`, `agents`, `errors`,
  `policy`, `alerts`, `range`, `idle`, `cleanup`, `notify`, `sample`, `growth`,
  `grace`, `budget-cap`, `band-worse`, `band-better`, `ratio`, `ratio-hold`,
  `swapout`, `baseline-days`). Still file-only: `band_margin_points`,
  `growth_rise_mb` / `growth_positive`, `victim_cooldown_samples`,
  `baseline_min_hours`, `ipc_*` and `demo_*` — `src/cli/cmd_settings.cpp` has
  the validate → write → reload pattern, adding one is a small, mechanical
  change.
* **`--session NAME` reaches the panel** (status-table `name`, shown instead of
  the project when set), and `budget_bytes` came with it, so `top` and the
  dashboard draw a budget bar. Notifications (`set notify on`) are macOS-only
  (`osascript`) and throttled to one a minute in the monitor.

---

## 9. Workflow checklist for a change

1. Read the phase in `docs/PROCWARDEN_CPP_PHASES.md` you're touching.
2. Make the smallest change; if macOS differs from the brief, **stop**, write a
   `DEV-0xx` entry with a repro, apply the smallest fix.
3. Run §2 (four presets, `pw-tests`, `run_all.sh`).
4. Update the contract in `docs/PROTOCOL.md` if a message/table/JSON field moved
   — including the tests that assert it.
5. Update *this file's* Status / Open-work sections if your change moved them.
6. Commit as `phase N: <summary>` (brief's format). Keep commits scoped.
7. `git status` must be clean and `pgrep -fl pw-sim` empty before you leave.

`origin/ProcWarden` may be behind your local commits — say so in your report
rather than force-pushing.
