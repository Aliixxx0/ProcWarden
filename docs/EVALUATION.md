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

Reproduce with `bash tests/scenarios/10_evaluation.sh` (the three leak rates),
`bash tests/scenarios/04_setsid_escape.sh` (the single escape) and
`bash tests/scenarios/20_escape_share.sh` (the escape share below).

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
4. **Escapes: 5/5 caught, share 100 %.** `20_escape_share.sh` starts the daemon
   with `--record`, runs `procwarden run -- pw-sim agent --phase Build --mb 60
   --escape-count 5` (five workers, each fork + `setsid()`, each still
   reporting through the pipe), and polls `watch --json` until the status table
   reports `escaped == 5` — which it does. It then writes the truth sidecar
   `<recording>.escapes` (`5`) next to the CSV and runs `pw-eval`, whose
   escapes column prints:

   ```
   rio.N4p65K/escape-share.csv       -        9  12.81G  +0.06G   +3.81G       9         0( 0.0%)/  8(88.9%)         0( 0.0%)/  5(55.6%)    100%
   ```

   (the file name is the throw-away recording, truncated to its last 27
   characters; the stress and false/missed columns belong to the metrics 1 and
   2 rules — this run was taken while three other builds ran concurrently on
   this machine, so they are not zero and are not what this run measures).

   The same run also shows the escapee is still a *member* of the session and
   runs in its own process group (`pgid == pid`, so `kill(-pgid)` would have
   missed it — only the per-pid signal path reaches it); `04_setsid_escape.sh`
   re-checks that for the single-escapee (`--escape`, N = 1) case, which is the
   default and is unchanged.

   **Honest caveats.** (a) This is one run with five escapees on an otherwise
   normal session: the share is exact for that run (5 caught of 5 spawned),
   not a statistical rate — with N = 5 a single miss would already print 80 %,
   so do not read 100 % as a population estimate over many escapes. (b) The
   share is `max(escaped column) / truth`, capped at 100 %: it is a *concurrent
   count* comparison, so it proves the daemon had all five escapees flagged at
   the same time, not that it tracked each pid's identity separately — pid
   identity (`(pid, start time)`) is covered by scenario `05_pid_reuse.sh`.
   (c) The truth file is written by the scenario from what it asked `pw-sim`
   to spawn, so a run where the simulator failed to fork all five would show
   up as an under-count, not be hidden.

### A note on demo scale

See the next section: the full-scale demo is measured, not speculated.

## Full-scale demo (`tests/scenarios/fullscale_demo.sh`)

The brief's numbers come from `pw-sim demo --scale 1.0`, which pins ~13.4 GB of
dirty pages. This is the one workload on this machine that can push the kernel
into its own stress signals, so it is an **opt-in** script (it needs the whole
machine for about a minute and it thrashes):

```sh
bash tests/scenarios/fullscale_demo.sh                          # scale 1.0
PW_FULLSCALE_SCALE=1.2 bash tests/scenarios/fullscale_demo.sh   # past physical RAM
```

It records every second, traces the kernel's own buckets every 5 s, then prints
the `pw-eval` report. Measured on this 16 GB Mac, scale 1.0 held for 40 s:

```
baseline used = 11.70 GB
  t=5  s workers=412 footprint=13.47 GB | free=0.07 active=3.55 inactive=3.53 compressor=5.97 | swap=4.33 GB
  t=20 s workers=412 footprint=13.47 GB | free=0.08 active=3.63 inactive=3.61 compressor=5.85 | swap=4.33 GB
  t=40 s workers=412 footprint=13.47 GB | free=0.08 active=3.60 inactive=3.58 compressor=5.87 | swap=4.33 GB

samples            : 73
used  start -> peak -> end : 11.70 -> 12.08 -> 11.57 GB
swap peak          : 4.33 GB
max pressure level : 1   (>=2 samples: 0)
swap-out samples   : 0
ORANGE/RED samples : 0   (band fires: 0)
normal range high  : 9.00 GB   overshoot = +3.08 GB
```

**What this shows**

1. **The workload really was held:** `footprint` (`ri_phys_footprint`, which
   includes compressed pages) sits at **13.47 GB** for the whole window - the
   brief's 13.3 GB scale-1.0 target - with all 412 workers alive. Nothing was
   killed.
2. **`used` only moves +0.38 GB** because it is `active + wired + compressor`:
   this machine idles with ~5.9 GB already in the compressor (cold pages of
   long-running apps), the demo's pages are compressed rather than becoming
   active, and file cache leaves `active` at the same time. The buckets
   `3.6 active + ~2.3 wired + 5.9 compressor ~ 11.8 GB` match the recorded
   `used`.
3. **The kernel never raised pressure, and it was right not to.** `free`
   collapsed to **0.07 GB**, but 3.6 GB of *inactive* file cache was still
   reclaimable and `vm.swapouts` never moved (swap stayed at 4.33 GB), so
   `memorystatus` stayed at `normal (1)` for all 73 samples. That is the
   ground-truth column `pw-eval` judges against.
4. **Consequences for the rules:** with no stress samples both rules recorded
   **0 false positives and 0 misses**, and `pw-eval` says recall is undefined
   rather than printing a fake 100 %. The band reached **YELLOW**
   (avail = (16 - 12.08) / 16 = 24.5 %) and no further: ORANGE needs `used` >
   12.8 GB and RED > 14.4 GB, i.e. the workload would also have to consume the
   inactive cache.
5. **Reproducing the brief's RED sample** needs demand beyond physical RAM
   (`PW_FULLSCALE_SCALE=1.2`) or a machine whose file cache is already gone
   (`purge` needs root here: `Unable to purge disk buffers: Operation not
   permitted`). Both knobs are in the script; neither number is faked.

## What is covered by tests instead

* Exact band boundaries, hysteresis (3 worse / 10 better + 5 points), swap-out
  escalation, pressure escalation, the budget's three consecutive samples, the
  no-victim case and observe mode emitting `WOULD` only:
  `tests/unit/test_decision.cpp`.
* Scenario `07_observe_vs_enforce.sh` proves the default is observe and that
  switching to enforce needs a settings change plus `SIGHUP`.
* Scenario `05_pid_reuse.sh` proves an unregistered pid is refused and a stale
  target no longer resolves to a session.
