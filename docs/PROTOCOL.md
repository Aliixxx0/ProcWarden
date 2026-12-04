# ProcWarden protocol

This document is the contract between the C++ core and any client (the CLI,
the IDE extension, the test scripts). It is stable from Phase 0 onward.

## 1. Message queue (Lab 6)

One System V queue, `key = ftok("~/.procwarden/key", 'Q')`, permissions `0600`.

`PwMsg` is fixed-size and trivially copyable; the payload after `mtype` is at
most 248 bytes because the default macOS queue (`msg_qbytes`, 2048 bytes on the
lab machines) is small.

| Field | Meaning |
|---|---|
| `mtype` | `1` URGENT to daemon, `2` NORMAL to daemon, `>2` reply to client pid |
| `op` | operation (`REGISTER`, `HEARTBEAT`, …) |
| `client_pid` | sender pid (used as reply `mtype`) |
| `sess_id` | session id, 0 if unknown |
| `root_pid` | `REGISTER`: root child pid. Control ops: pid hint so `<pid>` works as a target |
| `a`, `b` | small integer arguments (reply code, flags) |
| `c` | 64-bit argument (bytes, start-time usec, plan hash) |
| `text[168]` | project path, label, phase, error text |

Argument conventions per operation:

| Op | `text` | `a` | `b` | `c` |
|---|---|---|---|---|
| `ADMIT_REQ` | `path \x1f name \x1f tool \x1f phase \x1f detach-policy` | bit0 = `--pausable` | 1 when the tool is a sim | budget bytes |
| `REGISTER` | `owner_start_sec,owner_start_usec` | pgid | root start usec | root start sec |
| `DETACHED` | detach policy (`stop`, `keep`, `stop10m`) | — | — | — |
| `ADOPT` | `tool \| project \| path \| pgid` | — | — | — |
| `REPLY` | message (error text, plan summary) | reply code (§5) | extra (position, item count) | hash / result |

The daemon reads with `msgrcv(q, &m, SZ, -2, 0)`: a negative `msgtyp` returns
the lowest type first, so URGENT (KILL, CANCEL, APPROVE_CLEANUP) is served
before NORMAL requests. **macOS implements the negative `msgtyp` as an upper
bound in FIFO order**, so `MsgQueue::recv()` probes types `1..|msgtyp|`
non-blocking first; see DEV-001 (private deviations notes). Replies use
`mtype = client_pid`.

## 2. Shared-memory status table (Lab 6)

`key = ftok("~/.procwarden/key", 'S')`, under 1 MB. One writer (the daemon),
many readers. The writer increments `header.seq` to an odd value, writes, then
increments again to even. Readers retry while `seq` is odd or changed.

```
header{magic,version,seq,sample_no,t_usec}
sys{total,used,phys_free,compressed,cache,swap_used,swap_total,pressure_level,processes,band,enforce,pad}
normal{low_gb,high_gb,mode}
sessions[64]{id,tool,project,name,phase_mask,state,members,footprint,rss_upper,budget_bytes,usual_gb,ratio,owner_alive}
agents[16]{sess_id,phase,footprint,idle_bytes,status}
procs[512]{pid,ppid,pgid,sess_id,phase,footprint,rss,state,escaped}
ring[120]{t_usec,ram,swap}          // last 60 s at 0.5 s resolution
cleanup{plan_hash,state,items[16]{kind,label,detail,bytes,status}}
```

`sess_id == 0` in `procs[]` means *unmanaged*: listed for information, never
acted on automatically.

`sys.cache` is file cache the kernel can drop on its own (inactive + purgeable
+ speculative pages). `sys.pad` bit0 tells a reader that `total` was set by hand
with `procwarden set ram …` instead of being auto-detected from `hw.memsize`.

## 3. JSON stream (Lab 5 pipe)

`procwarden watch --json` attaches the table read-only and writes one JSON
object per line to stdout every 500 ms. It has no other side effects and exits
when stdout closes (`EPIPE`).

```json
{"t":1732712345.5,
 "ram":{"used_gb":14.2,"total_gb":16,"cached_gb":3.4,"free_gb":0.1},
 "swap":{"used_mb":3891},
 "cache_gb":3.4,
 "processes":412,
 "pressure":"high",
 "band":"RED",
 "normal":{"low_gb":5,"high_gb":9},
 "agents":[{"phase":"Test","gb":1.4,"idle_gb":2.1,"status":"done"}],
 "sessions":[{"tool":"opencode","project":"my-saas-app","gb":7.7,"usual_gb":4.5,"ratio":1.7}],
 "chart":[[1732712345.5,14.2,3.8]],
 "cleanup":{"ram_gb":8.8,"disk_gb":7.1,
            "items":[{"label":"6 app simulations","bytes":4939212390,"kind":"ram","status":"ready"}]}}
```

`pressure` is one of `normal`, `warning`, `critical`. `band` is one of
`GREEN`, `YELLOW`, `ORANGE`, `RED`.

**Lean stream — `watch --json --no-procs`.** The `procs` rows are up to 512
process objects (~100 KB of every line), which an IDE panel usually does not
need. `--no-procs` keeps every other key and leaves **`procs` present but
empty** (`"procs":[]`), so readers can test `d["procs"].length` without a key
existence check; `escaped` still reports the real count. The flag only exists
with `--json` (without it the dashboard never printed rows, so the CLI rejects
it with exit 2). `status --json`, `watch` without `--json`, and `top` are
unaffected and always carry the full rows.

The stream is a superset of the example above so one reader can drive every
command; the extra keys are:

| Key | Meaning |
|---|---|
| `schema` | contract version of this stream (currently `1`); bump only when a field an IDE reader uses goes away |
| `sample_no`, `t_usec`, `enforce` | sequence/time of the sample, and whether automatic enforcement is on |
| `total`, `used`, `swap_used`, `swap_total`, `swap_mb` | raw byte counts behind `ram`/`swap` |
| `cache_gb`, `ram.cached_gb`, `ram.free_gb` | file cache and free memory, in GB |
| `normal.mode` | `auto` (learned) or `manual` |
| `sessions[].id`, `.state`, `.members`, `.footprint`, `.owner_alive` | targets for `ctl` and for the panel |
| `sessions[].name`, `.budget_gb` | the `--session NAME` label and the session's soft budget (0 when unset) |
| `agents[].sess_id`, `.footprint`, `.idle_bytes` | lane rows |
| `procs[]`, `escaped` | the §2 process rows and how many of them left the session pgid |
| `cleanup.hash`, `.state`, `.count` | the approval token and its state |

## 4. Project folder `.procwarden/`

| File | Content |
|---|---|
| `settings.json` | watch list, normal range, alerts, cleanup permission, enforce |
| `sessions.json` | sessions the user chose to watch |
| `cleanup-rules.json` | phase patterns, cache locations and clear commands, never-touch list |
| `history/YYYY-MM-DD.jsonl` | one line per 10 s: totals and per-session lanes |

`storage:"local"` keeps the folder in the project `.gitignore`;
`storage:"shared"` removes that line but keeps `.procwarden/history/` ignored.

Machine-wide settings live in `~/.procwarden/config.json`. They are changed
with `procwarden set`, which validates the value, writes the file atomically
and sends `SETTINGS_RELOAD` so a running daemon picks it up:

| Key | Command | Meaning |
|---|---|---|
| `ram_gb` | `set ram 8G` / `set ram auto` | capacity for percentages and bands; `0` = auto-detect `hw.memsize` |
| `max_active_sessions` | `set agents 1..64` | how many sessions may run at once |
| `errors` | `set errors quiet\|normal\|verbose` | how much the daemon logs (`quiet` keeps warnings+errors) |
| `notify` | `set notify on\|off` | macOS notification when the band worsens or an action fires (off by default) |
| `alerts`, `normal_range`, `idle_seconds`, `cleanup` | `set alerts …`, `set range 5-9`, `set idle 120`, `set cleanup always-ask` | reminders, the normal range, when a lane counts as idle; `cleanup` only accepts `always-ask` |
| `enforce` | `set policy observe\|enforce` | `observe` (default) only logs what it would do |
| `band_worse_samples`, `band_better_samples` | `set band-worse 1-100`, `set band-better 1-100` | hysteresis: samples a band must stay worse before it drops, and samples it must stay better (plus `band_margin_points`) before it recovers |
| `ratio_threshold`, `ratio_hold_s` | `set ratio 1.0-10.0`, `set ratio-hold 1-600` | "N times usual" before the UI says so, and how many seconds it must stay there |
| `swapout_hits`, `swapout_window` | `set swapout <hits>/<window>` (each 1-20, `hits <= window`, e.g. `5/10`) | swap-out samples needed inside that many samples to push the band up |
| `baseline_days` | `set baseline-days 1-365` | how far back the "normal range" looks |
| `sample_interval_ms`, `grace_ms`, `growth_mb_s`, `budget_cap_percent` | `set sample 200-60000`, `set grace 1-3600`, `set growth 0.1-1000`, `set budget-cap 1-100` | sampling rate, SIGTERM grace, growth threshold, budget ceiling |

`procwarden settings [--json]` prints all of them with a plain-language
explanation of what each one changes.

## 5. Recording (`procwardend --record file.csv`)

One row per 1 s sample, used by `pw-eval` (private evaluation notes):

```
t,used_gb,total_gb,swap_gb,normal_high_gb,pressure,swapout,band,actions,escaped,members
```

## 6. Reply codes

| Code | Meaning |
|---|---|
| 0 | OK |
| 1 | ADMIT |
| 2 | QUEUED (position in `a`) |
| 3 | REFUSED |
| 4 | TIMEOUT |
| 5 | ERROR (text carries the message) |
| 6 | STALE_HASH (cleanup approval rejected) |
| 7 | BUSY |

## 7. CLI exit codes

| Code | Meaning |
|---|---|
| 0 | success |
| 75 | `run`: daemon unreachable, admission refused, or the `--wait` window expired while queued (`EX_TEMPFAIL`) |
| 130 | `run`: interrupted (`SIGINT`) while queued — `CANCEL` is sent URGENT |
| 127 | `run`: the workload could not be `execvp`ed (errno reported on stderr) |
| 128+*n* | the workload was killed by signal *n* |

## 8. CLI JSON outputs

Every command the IDE might shell out to prints exactly one JSON object per
run (add `--json` where it is not the default). These are part of the same
contract: adding a field is fine, removing one means bumping `schema`.

| Command | Shape |
|---|---|
| `status --json` | the §3 stream object; when the daemon is down it falls back to `{"daemon":false,…}` built from local samples |
| `watch --json [--once] [--no-procs]` | the §3 stream, one line per interval; `--once` prints exactly one line and exits by itself; `--no-procs` leaves `procs` present but empty (§3) |
| `settings --json` | all config keys plus `config_path` and `detected:{ram_gb,used_gb,swap_gb,cache_gb}` |
| `doctor --json` | `{"ok","warn","fail","checks":[{check,status,detail}]}` with `status` in `ok\|warn\|fail`; exit status is 1 when `fail > 0` |
| `history --json` | `{"days","files","samples","first","last","used_gb":{min,avg,max},"swap_gb":{max},"range":{low_gb,high_gb,mode,learned},"series":[[t,used_gb,swap_gb]]}` |
| `cleanup plan --json` | `{"hash","state","ram_gb","disk_gb","items":[{label,detail,bytes,kind,status}]}` |

A panel built on these five needs no parsing of human output at all: the
human forms (`settings`, `doctor`, `history`, `cleanup plan`) are the same data
with colours and explanations.
