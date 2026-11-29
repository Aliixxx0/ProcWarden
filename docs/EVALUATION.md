# Evaluation

Phase 13 of `docs/PROCWARDEN_CPP_PHASES.md` asks for three things: false and
missed triggers of the pure **percentage rule** and the **combined rule**
against kernel ground truth, the **overshoot** for leak rates of 10 / 50 /
100 MB/s, and the **share of escapes** the daemon catches. This document is the
report `pw-eval` produced, plus what the numbers mean.

## How it is measured

```
procwardend --record eval.csv      # one row per 1 s sample
pw-eval --rates 10,50,100 a.csv b.csv c.csv
```

CSV schema (written by the daemon):

```
t,used_gb,total_gb,swap_gb,normal_high_gb,pressure,swapout,band,actions,escaped,members
```

| Quantity | Definition |
|---|---|
| `used` | `(active + wired + compressed) * page_size` from `host_statistics64` |
| percentage rule (a) | `band_from_available()` — GREEN ≥ 40 %, YELLOW 20–40 %, ORANGE 10–20 %, RED < 10 % of `total − used` |
| combined rule (b) | the band the daemon actually published: percentage **plus** kernel pressure ≥ warning, swap-out in ≥ 5 of 10 samples, and 3-worse / 10-better-with-5-points hysteresis |
| ground truth | a sample where `pressure ≥ warning (2)` **or** a page was swapped out in that second |
| false trigger | rule fires while ground truth is quiet |
| missed trigger | ground truth fires while the rule is quiet |
| growth | `peak(used) − used` at the first sample of the run |
| overshoot | `max(0, peak(used) − normal_high)` — how far the run pushed the machine above the learned/manual normal range |
| escapes | the daemon's `escaped` count (a `setsid` member); with a `<file>.escapes` sidecar holding the number the scenario actually spawned, `pw-eval` prints the caught share |

Reproduce with `bash tests/scenarios/10_evaluation.sh` (the three leak rates)
and `bash tests/scenarios/04_setsid_escape.sh` (the escape case).

## Environment

* 16 GB Apple Mac, 8 cores, 16 KB pages, macOS 26.5.2, Apple clang 17.
* Baseline `used` = 9–11 GB (the machine is running other work), so the learned
  normal range in these runs is the manual default **5–9 GB**.
* One daemon, observe mode, 1 s samples; the leak runs use
  `pw-sim app --mb 60 --leak-mb R --leak-after 2` (the worker touches one page
  every 4096 B, so the memory really becomes dirty).

## Results (`10_evaluation.sh`, 126 samples)

| run | leak rate | samples | peak used | growth | overshoot | ground-truth samples | pct false/missed | comb false/missed |
|---|---|---|---|---|---|---|---|---|
| eval-10 | 10 MB/s | 32 | 9.55 G | +0.28 G | **+0.55 G** | 0 | 0 / 0 | 0 / 0 |
| eval-50 | 50 MB/s | 32 | 10.36 G | +0.69 G | **+1.36 G** | 0 | 0 / 0 | 0 / 0 |
| eval-100 | 100 MB/s × 60 s | 62 | 10.58 G | +1.04 G | **+1.58 G** | 0 | 0 / 0 | 0 / 0 |

```
combined rule: 126 samples, 0 ground-truth triggers, 0 fires, 0 false, 0 missed
               (precision undefined, recall undefined)
```

### Reading the table

1. **Overshoot grows with the leak rate** (+0.55 → +1.36 → +1.58 GB), which is
   the expected ordering: a faster leak leaves less time before the machine
   crosses the top of the normal range, and observe mode never intervenes.
2. **Growth is smaller than `rate × duration`.** At 10 MB/s the measurement
   matches the injected bytes almost exactly (0.28 G in 30 s ≈ 0.30 G). At 50
   and 100 MB/s macOS compresses the cold dirty pages and evicts file cache, and
   neither is charged the same way as active pages, so `used` under-reports the
   nominal leak. This is DEV-006 in `docs/DEVIATIONS.md`; it is a property of the
   metric, not a bug in the simulator (`pw-sim`'s own RSS grows at the requested
   rate — verified with `ps -o rss=`).
3. **No ground-truth events fired.** In all three windows `kern.memorystatus_vm_pressure_level`
   stayed at `normal (1)` and `vm_statistics64.swapouts` never moved: the kernel
   still had reclaimable inactive file cache (≈ 5 GB), so it was not under
   pressure even at 10.58 GB used. Both rules therefore produced **0 false
   positives** and, with no events present, could not miss anything either.
   Recall is only meaningful on a recording that contains at least one stress
   sample; `pw-eval` says so explicitly instead of printing a fake 100 %.
4. **Escapes.** `04_setsid_escape.sh` reports the daemon catching the
   `setsid()` worker: 1 escaped process tracked, still a member of the session,
   and running in its own process group (`pgid == pid`, so `kill(-pgid)` would
   have missed it). Writing `<file>.escapes` next to a recording turns the same
   escape count into a percentage in this report.

### A note on the demo scale

`pw-sim demo --scale 1.0` reports `mb=13348` (the brief's 13.4 GB of simulated
work) but the machine's `used` only rises by ~1.6 GB: the workload displaces
file cache, which leaves `active` at the same time as the new anonymous pages
enter the compressor. The band correctly stays YELLOW because the *available*
percentage (31–34 %) matches what the kernel could still hand out. Forcing a RED
sample therefore needs a machine with little reclaimable cache, not more leak.

## What is covered by tests instead

* Exact band boundaries, hysteresis (3 worse / 10 better + 5 points), swap-out
  escalation, pressure escalation, the budget's three consecutive samples, the
  no-victim case and observe mode emitting `WOULD` only:
  `tests/unit/test_decision.cpp`.
* Scenario `07_observe_vs_enforce.sh` proves the default is observe and that
  switching to enforce needs a settings change plus `SIGHUP`.
* Scenario `05_pid_reuse.sh` proves an unregistered pid is refused and a stale
  target no longer resolves to a session.
