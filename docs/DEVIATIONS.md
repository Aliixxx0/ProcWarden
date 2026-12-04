# DEVIATIONS

Documented differences between `docs/PROCWARDEN_CPP_PHASES.md` and what this
macOS machine actually does, plus the smallest fix we chose. Nothing is
quietly redesigned; every entry names a repro and a test.

Measured limits on the team Macs: `msg_qbytes` = **2048 bytes** and
`kern.sysv.shmmax` = **4194304 bytes** (4 MB). The status table is ~35 KB.

---

## DEV-001 — negative `msgtyp` is a bound, not a priority ordering (Phase 1)

**Spec (§3.2):** "The daemon reads with `msgrcv(q, &m, SZ, -2, 0)`. Lab 6: a
negative `msgtyp` returns the lowest type first, so KILL, CANCEL and APPROVE
are served before NORMAL requests."

**Observed:** On macOS 26.5.2 / Apple clang 17, a negative `msgtyp` behaves as
an **upper bound in FIFO order**: the call returns the *oldest* message whose
type is `<= |msgtyp|`, not the lowest type. Repro (types 3, 1, 2 sent in that
order):

```
msgrcv(-3) -> type 3
msgrcv(-3) -> type 1
msgrcv(-3) -> type 2
```

Test that catches it: `tests/unit/test_os.cpp`, case
"Lab 6: negative msgtyp serves URGENT before NORMAL" (sends NORMAL then
URGENT and expects URGENT back).

**Fix (smallest possible):** keep one queue and the negative `msgtyp` API, but
make `MsgQueue::recv()` emulate "lowest type first": when `msgtyp < 0`, probe
exact types `1..|msgtyp|` with `IPC_NOWAIT`, then fall back to the kernel's
blocking `msgrcv(msgtyp)`. For the daemon's `-2` this means URGENT (type 1) is
always drained before NORMAL (type 2). The only window is a URGENT message
arriving between the probe and the blocking call; the loop re-probes every
iteration, so the worst case is one NORMAL request served first.

---

## DEV-002 — ASan hangs and TSan crashes at runtime on macOS 26.5 (Phase 0)

**Spec (§1.3):** presets `debug` (ASan + UBSan), `tsan`, `release`; Phase 1
"done when the lab-check tests pass under ASan and TSan".

**Observed:** both presets **build** cleanly, but the sanitizer runtimes
themselves are broken on this OS/toolchain pair (Apple clang 17.0.0, arm64):

- ASan: hangs during runtime initialization, before `main`
  (`AsanInitInternal -> InitializeShadowMemory -> get_dyld_hdr`). A
  hello-world built with `clang++ -fsanitize=address` also hangs.
- TSan: immediate SIGSEGV (exit 139) for any program, including hello-world.
- UBSan alone works correctly.

Repro: `python3 -c 'import subprocess; subprocess.run(["build/debug/bin/pw-tests"], timeout=6)'`
times out; the TSan binary exits with signal 11.

**Fix (smallest possible):** keep the `debug` and `tsan` presets exactly as
specified (they work on a Mac with a working sanitizer runtime), and add a
`ubsan` preset (`-fsanitize=undefined`) as the sanitizer gate for this
machine. Release (`-Werror`) and UBSan are what we run in the phase checklist;
revisit when macOS or the Command Line Tools updates its sanitizer runtime.

---

## DEV-003 — `ps` RSS under-reports dirty-but-cold memory (Phase 2/4)

**Observed:** a process that has dirtied tens of MB (one write per 4096-byte
page, never freed) can still show an `rss` of a few hundred KB in `ps`. macOS
compresses dirty pages that are not re-accessed, and compressed pages leave
the resident set.

**Consequence:** RSS is only an upper bound for what a workload really holds.
The sampler therefore uses `ri_phys_footprint` from
`proc_pid_rusage(RUSAGE_INFO_V2)` as the primary metric (it includes
compressed pages), and publishes `rss` alongside it. The
`[footprint, RSS]` range is itself a teaching point in the proposal.

---

## DEV-004 — cache paths must be verified per machine (Phase 11)

The brief lists npm (`~/.npm/_cacache`), pnpm (from `pnpm store path`), bun
(`~/.bun/install/cache`) and Biome cache/log paths. On the lab Macs only some
of these exist. Measured on this machine:

| cache | path | size |
|---|---|---|
| npm | `~/.npm/_cacache` | **3.9 GB** |
| bun | `~/.bun/install/cache` | **11 GB** |
| pnpm | `~/Library/pnpm/store` | not present |
| Biome | `~/Library/Caches/dev.biomejs.biome` | present (the live server's `--log-path`, `biome-logs/`) |

The planner records the *measured* size of each path and the cleaner uses the
tool's own command when present (`npm cache clean --force`,
`pnpm store prune`, `bun pm cache rm`); a missing path is reported as
`bytes: 0` and never invented. `measure_caches()` additionally runs
`pnpm store path` because the store can be relocated by the user, and reads
`~/.procwarden/cleanup-rules.json` (then the project's
`.procwarden/cleanup-rules.json`) for the authoritative path list. Paths are
checked with `realpath` and must stay inside `$HOME`.

---

## DEV-005 — `KERN_PROCARGS2` only shows the argv/environment an `execve` copied (Phases 4/6)

**Spec (Phase 6):** membership resolves a process's phase as *tag → command
rule → parent*, where the tag is the `PW_PHASE` environment variable.

**Observed:** a process that calls `setenv("PW_PHASE", …)` **after a plain
`fork()`** is invisible to `sysctl(KERN_PROCARGS2)` — the kernel reconstructs
argv/env from the argument area the `execve` copied, and libc puts the new
variable into a heap-allocated `environ` array. Repro (project rules set to a
pattern that matches nothing, so only the tag can classify):

```
procwarden run -- pw-sim agent --phase Build   # worker setenv()s after fork
watch --json  ->  procs[0].phase == "None"      # tag not readable
```

The same worker read back correctly as soon as the launcher had exported
`PW_PHASE` before `execvp()` (the `execve` copies it into the argument area).

**Consequence:** without a fix the demo's four lanes would all fall back to the
command rule (`pw-sim` → Test) and the panel would show a single Test lane.

**Fix (smallest possible):** `pw-sim` keeps `fork()` for every worker (Lab 3)
but the child now `execvp`s itself as `pw-sim __worker --mb … --phase …
--report-fd …`, and the parent exports `PW_PHASE` **before** the `fork()`.
The phase therefore reaches the daemon through both channels (tag *and* the
`--phase` command pattern). Test: `tests/scenarios/10_evaluation.sh` and the
demo scenario show `Plan`, `Build`, `Test`, `Review` lanes in `watch --json`.

---

## DEV-006 — `used` grows slower than the workload's footprint (Phases 8/9/13)

**Observed:** `used = (active + wired + compressed) * page_size` (the metric
the brief's "physical RAM" maps to) grows by *less* than the memory a workload
really pins. While `pw-sim demo --scale 0.5` (6.5 GB of dirty pages) runs:

```
vm_stat (16 KB pages): free 80 MB, active 4.9 GB, inactive 4.9 GB, wired 2.3 GB
pw-sim workers:         rss 3.3 GB + ~3.4 GB charged to the compressor
used:                   9.0 GB -> 10.6 GB   (+1.6 GB)
```

The missing bytes are file cache leaving `active` (it is *not* part of `used`)
while the workload's pages enter the compressor. `kern.memorystatus_vm_pressure_level`
stayed at `normal (1)` the whole time, because ~5 GB of inactive file cache was
still reclaimable.

**Consequences, all reflected in `docs/EVALUATION.md`:**

* `available = total − used` still matches what the kernel could hand out
  (31–34 % ≈ free + inactive), so the **band** is right.
* Growth/overshoot for a leak run are reported as measured, never scaled up to
  the nominal `rate × duration`.
* Kernel pressure and swap-outs did not fire in the recorded windows, so
  `pw-eval` reports the ground-truth count as 0 and prints an explicit note
  instead of a fake recall number.

---

## DEV-007 — session discovery is consent-only (Phase 6)

**Spec:** sessions started outside `run` (for example an `opencode` that is
already running) are *found* from `sessions.json` match rules using
`PROC_PIDVNODEPATHINFO`'s cwd, and *registered with consent* — "never adopt
silently".

**Implemented:** consent is the only admission path: `procwarden ctl adopt
--tool … --project … --path DIR --pgid N` sends `ADOPT`, and the daemon only
takes over the members reachable by that pgid (or by the `PW_SESSION` tag).
`cwd_of()` is wired for project matching, but the daemon deliberately does not
walk the process table looking for candidate sessions — with no consent request
there is nothing to report it to, and a background scan would be exactly the
"silent adoption" the brief forbids. Tests: `05_pid_reuse.sh` (an unregistered
pid is refused), `02_launcher_sigkill.sh` (adopted/detached sessions are still
acted on only through their registration).

---

## DEV-008 — `timeout` is not guaranteed on macOS, and runners have no graphify (Phase 13)

**Spec (Phase 13):** `tests/scenarios/*.sh` must run the end-to-end checks.
That assumes a normal POSIX userland: a `timeout` command, and the tools the
product integrates with.

**Observed:**

1. The first two CI runs of `.github/workflows/ci.yml` failed in the scenario
   step (configure, build, unit tests and ubsan were green). The scenario
   suite's own helper called `timeout 3 …` in `common.sh::watch_json`, and
   scenarios 10, 12, 18 and `fullscale_demo.sh` called it directly. `timeout`
   exists on this Mac (`/usr/bin/timeout`) but is not something macOS
   promises; when it is missing every scenario that reads the status stream
   fails immediately with `timeout: command not found`.
2. GitHub's macOS runners do not have **graphify** installed. `procwarden
   install` and `procwarden doctor` refuse without it by design (README,
   install gate), so any assertion that they *succeed* fails there - even
   though the refusal is the correct behaviour.

**Fix (smallest that works everywhere):**

* `common.sh` grew `with_timeout <secs> <cmd…>`: it uses `timeout` when the
  command exists, otherwise it runs the command in the background and polls.
  The fallback deliberately does **not** spawn a watchdog process: a watchdog's
  orphaned `sleep` inherits this script's stdout, and whoever launched us then
  waits for EOF forever - the same hang class as the `EXIT`-trap bug above.
  It TERMs at the deadline and KILLs 2 s later.
* Scenarios 10, 12, 18 and `fullscale_demo.sh` call `with_timeout` instead of
  `timeout`.
* `have_graphify()` / `skip()` guard the graphify-only assertions: 18 skips one
  line, and 19 asserts that `doctor` **fails and blames graphify** rather than
  asserting it passes. `ci.yml` lost its graphify special-case entirely, so the
  suite is identical on a laptop and on a runner.

**Tests:** the fallback was checked directly (fast command keeps its exit
status: 7; a 1 s window TERMs a 30 s command after 3 s with status 143; no
stray processes left); scenarios 18 and 19 were re-run with `PATH` stripped of
graphify (18: 27 ok + 1 skip, 19: all ok with `doctor fails and blames
graphify`); the full suite with graphify present: 19/19 in 429 s.

---

## DEV-009 — session discovery exists, but the scan lives in the CLI (Phase 6)

**Spec (Phase 6):** sessions started outside `run` are *found* from
`sessions.json` match rules (tool + project working directory, via
`PROC_PIDVNODEPATHINFO`'s cwd) and *registered with consent* - "never adopt
silently". DEV-007 recorded the "no scan" cut; this entry describes the
implemented half and narrows DEV-007: **the scan exists now, but it is a
read-only client-side listing** - the daemon still never walks the process
table on its own, so there is still no background discovery and no path to
adoption that a human (or the IDE's "Start watching" button) did not take.

**`match` keys** (documented in `include/pw/core/discovery.hpp`, all present
keys are ANDed):

| key | meaning |
|---|---|
| `cwd` | exact project working directory of the candidate |
| `comm` | ECMAScript regex searched in the 16-char process name |
| `argv` | ECMAScript regex searched in the joined argv (`cmdline_env`) |

A rule whose `match` object is empty matches **nothing**: a watch-list entry
has to say what to watch, so a stray entry can never sweep up the process
table. One hit per (rule, process); `id` is required (an entry without one is
skipped, because it could never be adopted by id).

**macOS difference (the one real deviation):** `cwd_of()` reports the
*resolved* path - on this Mac every `mktemp` project is `/var/folders/…` on
the command line but `/private/var/folders/…` in `PROC_PIDVNODEPATHINFO`, so
a literal comparison finds 0 candidates. Repro: init a project under
`$TMPDIR`, add `{"match":{"cwd":"$PROJECT"}}`, run a process with that cwd,
`procwarden discover` → `0 candidate(s)` with `/private/…` in the (debug)
listing. Fix: the *rule's* path is canonicalised with
`std::filesystem::weakly_canonical` in `load_watch_rules()` (`src/cli/
cmd_discover.cpp`), before the pure matcher sees it. The matcher itself stays
plain string equality (trailing `/` normalised), so it remains syscall-free
and testable from a snapshot.

**Shape of the implementation:**

* Pure logic - `include/pw/core/discovery.hpp` + `src/core/discovery.cpp`:
  `parse_sessions_json()`, `rules_need_cwd()/rules_need_argv()` (sampler
  hints, so `cwd_of()`/`cmdline_env()` are only read when a rule asks for
  them), and `discover_candidates(rules, procs, own_uid)` which never matches
  another uid, pid ≤ 1, or a key-less rule. Unit-tested from plain strings:
  `tests/unit/test_discovery.cpp`.
* Read-only listing - `procwarden discover` (== `procwarden ctl discover`)
  reads `<project>/.procwarden/sessions.json`, walks `snapshot()`, prints
  `candidate session=… tool=… project=… pid=… pgid=… cwd=…` and never
  contacts the daemon (works with it down). It skips pid ≤ 1, itself and its
  caller (the shell that sits in the project directory by construction).
* Consent - `procwarden ctl adopt --id s-… --pid N [--path DIR]` re-checks
  the pid against *its own* rule with the same pure matcher **before** any
  daemon contact and refuses a non-match ("no silent adoption"); labels
  (`tool`, `project`, `project_path`) come from the file, and the `s-…` id is
  carried in the optional 5th `|`-field of the existing `OP_ADOPT` text,
  where it is stored as `Session.name`. The daemon additionally rejects
  `pgid <= 0` and a process group already claimed by a live session (adopt is
  not allowed to fork a duplicate). The hand-made path
  (`--tool … --project … --path … --pgid N`) is unchanged.
* While wiring the round trip: `cmd_ctl` used to accept only `kReplyOk`, but
  the daemon answers `OP_ADOPT` with `kReplyAdmit` - so `ctl adopt` exited
  **1 even when it worked**. It now treats `kReplyAdmit` as success and
  prints the new session id (`ok: adopted session N`).

**Tests:** `tests/unit/test_discovery.cpp` (12 cases: match, no-match,
multiple projects, non-own-uid and pid 1 rejection, empty `match`, bad
regex, missing id, malformed file, sampler hints) and
`tests/scenarios/23_session_discovery.sh` (10 checks: discover lists exactly
the candidate; the unmatched pid is not listed, not adopted and survives;
unknown id and non-matching pid refused; adopt → members tracked and
`Session.name == s-…`; a second adopt of the same group refused).

---

## DEV-010 — copied macOS platform binaries die at exec (synthetic test processes)

**Spec (§Phase 13):** scenario tests need to stand in for a process the tests
must recognise (`biome`, for the stray-process item).

**Observed** (macOS 26.5.2, arm64): a *copied* platform binary cannot be used
as a fixture -

```
cp /bin/sleep /tmp/s && /tmp/s 0.1     -> exit 137 (killed: 9)
/bin/sleep 0.1                         -> fine
codesign --verify /tmp/s               -> passes, "Platform identifier=27"
```

Apple platform binaries appear sealed to the system partition, so the copy
gets SIGKILLed at `execve`. A shell script named `biome` is not a substitute
either: `proc_pidpath` / `pbi_comm` report the *interpreter* (`/bin/sh`), not
the script name, so the detector never sees the name it must match.

**Fix (smallest possible):** build the fixture instead of copying one —
`cc -o <tmp>/biome stray.c`, which both execs and carries the name.
`tests/scenarios/22_cleanup_disk.sh` does exactly that.

**Test:** `22_cleanup_disk.sh` runs its synthetic `biome` end-to-end (plan →
approve → reported) and never touches a real one.

---

## DEV-011 — `remove_tree_safe` refused every delete when `$HOME` sits under a symlinked prefix (Phase 11)

**Spec (§1.2 rule 9):** raw deletion is allowed only for paths inside `$HOME`,
after `realpath`, without crossing symlinks.

**Observed:** the candidate path was resolved with `realpath()` but `$HOME` was
not. On this Mac `$HOME` for the scenario scripts is under `$TMPDIR` =
`/var/folders/…`, and `/var` is a symlink to `/private/var`, so the prefix test
never matched: **every** cache deletion reported `failed` with 0 bytes.

```
repro (pre-fix build): bash tests/scenarios/22_cleanup_disk.sh
        -> cache item deleted nothing; "disk freed" reported 0
```

**Fix (smallest possible):** `realpath()` `$HOME` as well and compare
resolved-to-resolved, still rejecting anything that escapes it
(`src/daemon/cleaner.cpp`).

**Test:** scenario 22's cache directory is actually removed and the log shows
`≈ … GB disk freed`.
