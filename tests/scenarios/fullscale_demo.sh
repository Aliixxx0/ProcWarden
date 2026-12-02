#!/bin/bash
# Phase 13 - OPTIONAL full-scale demo (run by hand, not part of run_all.sh).
#
# The brief's target numbers come from `pw-sim demo --scale 1.0`, which pins
# ~13.4 GB of dirty pages. On a 16 GB Mac that is the only workload that can
# push the kernel into its own stress signals (memorystatus pressure and
# swap-outs), which is the ground truth `pw-eval` judges the rules against.
#
# It is kept out of run_all.sh on purpose: it needs the machine to itself for
# about a minute, and it will thrash. Run it when nothing else matters:
#
#     bash tests/scenarios/fullscale_demo.sh
#
# Knobs:  PW_FULLSCALE_SCALE=1.0   workload multiplier (1.0 = the brief's
#                                   13.4 GB; 1.2 = more than this Mac has)
#         PW_FULLSCALE_SECONDS=40  how long to hold it
#
# Prints the recording path, a per-minute trace and the pw-eval report.
set -u

SCENARIO_DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="${BIN:-$SCENARIO_DIR/../../build/release/bin}"
BIN="$(cd "$BIN" 2>/dev/null && pwd || echo "$BIN")"
[ -x "$BIN/pw-sim" ] && [ -x "$BIN/procwardend" ] || {
    echo "build first: cmake --build --preset release" >&2
    exit 2
}

SECONDS_TO_RUN="${PW_FULLSCALE_SECONDS:-40}"
SCALE="${PW_FULLSCALE_SCALE:-1.0}"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/pw-fullscale.XXXXXX")"
export HOME="$WORK/home"
mkdir -p "$HOME"
LOG="$WORK/warden.log"
CSV="$WORK/eval-fullscale.csv"
FAILED=""

cleanup() {
    [ -n "${LAUNCHER:-}" ] && kill -9 "$LAUNCHER" 2>/dev/null
    pkill -KILL -f "pw-sim" 2>/dev/null
    [ -n "${D:-}" ] && kill -9 "$D" 2>/dev/null
    wait "$D" 2>/dev/null
    echo
    echo "recording kept at: $CSV"
}

# Explicit teardown only: there is no EXIT trap, because bash fires EXIT traps
# inside every VAR="$(…)" subshell and would tear the recording down midway.
# INT/TERM are not inherited by subshells, so they are safe.
finish() {
    local rc=${1:-0}
    cleanup
    trap - INT TERM
    exit "$rc"
}
trap 'finish 130' INT
trap 'finish 143' TERM

pass() { printf '  ok   %s\n' "$1"; }
fail() { printf '  FAIL %s\n' "$1"; FAILED=1; }

# `timeout` is not guaranteed on every macOS (same fallback as common.sh):
# bound the command, TERM it if the window expires, then KILL the stragglers.
# Polls rather than spawning a watchdog, so no orphaned `sleep` keeps this
# script's stdout open after we are done.
with_timeout() {
    local secs=$1
    shift
    if command -v timeout >/dev/null 2>&1; then
        timeout "$secs" "$@"
        return $?
    fi
    "$@" &
    local pid=$!
    local start=$SECONDS
    while kill -0 "$pid" 2>/dev/null; do
        if [ $((SECONDS - start)) -ge "$secs" ]; then
            kill -TERM "$pid" 2>/dev/null
            sleep 2
            kill -KILL "$pid" 2>/dev/null
            break
        fi
        sleep 0.2
    done
    wait "$pid"
    return $?
}

echo "== full-scale demo: pw-sim demo --scale $SCALE for ${SECONDS_TO_RUN}s"
"$BIN/procwardend" --log "$LOG" --record "$CSV" &
D=$!
for _ in $(seq 1 60); do
    "$BIN/procwarden" status >/dev/null 2>&1 && break
    sleep 0.25
done
"$BIN/procwarden" status >/dev/null 2>&1 || { echo "daemon did not start" >&2; finish 1; }
sleep 1

START_USED=""
for _ in $(seq 1 20); do
    START_USED=$("$BIN/procwarden" status --json 2>/dev/null | python3 -c \
        'import json,sys
try:
    d = json.load(sys.stdin)
    print("%.2f" % (d.get("used", 0) / 2**30))
except Exception:
    print("0.00")' 2>/dev/null)
    [ "${START_USED:-0.00}" != "0.00" ] && break
    sleep 0.5
done
echo "  baseline used = ${START_USED:-?} GB"

with_timeout "$SECONDS_TO_RUN" "$BIN/procwarden" run --project "$WORK" -- \
    "$BIN/pw-sim" demo --scale 1.0 > "$WORK/demo.out" 2>&1 &
LAUNCHER=$!
sleep 3
SAMPLES=$((SECONDS_TO_RUN / 5))
[ "$SAMPLES" -lt 2 ] && SAMPLES=2
for i in $(seq 1 "$SAMPLES"); do
    sleep 5
    N=$(pgrep -f "pw-sim __worker" | wc -l | tr -d ' ')
    FP=$(with_timeout 3 "$BIN/procwarden" watch --json 2>/dev/null | tail -1 | python3 -c '
import json, sys
try:
    d = json.load(sys.stdin)
    s = d["sessions"][0]["footprint"] if d["sessions"] else 0
    print("%.2f" % (s / 2**30))
except Exception:
    print("?")' 2>/dev/null)
    V=$(vm_stat | awk '
        /Pages free/{free=$3}
        /Pages active/{active=$3}
        /Pages inactive/{inactive=$3}
        /occupied by compressor/{comp=$5}
        END {
            gsub(/\./, "", free); gsub(/\./, "", active)
            gsub(/\./, "", inactive); gsub(/\./, "", comp)
            printf "%.2f %.2f %.2f %.2f", free*16384/1073741824, active*16384/1073741824, inactive*16384/1073741824, comp*16384/1073741824
        }')
    read -r FREE ACTIVE INACTIVE COMP <<<"$V"
    SWAP=$(sysctl -n vm.swapusage | awk '{gsub(/M/, "", $6); printf "%.2f", $6/1024}')
    printf '  t=%-3ss workers=%-3s footprint=%-6s GB | free=%-5s active=%-5s inactive=%-5s compressor=%-5s GB | swap=%s GB\n' \
        "$((i * 5))" "${N:-0}" "${FP:-?}" "${FREE:-?}" "${ACTIVE:-?}" "${INACTIVE:-?}" "${COMP:-?}" "${SWAP:-?}"
done
wait "$LAUNCHER" 2>/dev/null
LAUNCHER=""
sleep 2
head -2 "$WORK/demo.out"
pkill -KILL -f "pw-sim" 2>/dev/null
sleep 3
kill -9 "$D" 2>/dev/null
wait "$D" 2>/dev/null
D=""

# ---- trace + summary -------------------------------------------------------
python3 - "$CSV" "$START_USED" <<'PY'
import csv, sys

path, start = sys.argv[1], float(sys.argv[2])
rows = list(csv.DictReader(open(path)))
if not rows:
    print("  FAIL no samples recorded")
    sys.exit(1)

def f(r, k):
    return float(r[k])

peak = max(f(r, "used_gb") for r in rows)
last = f(rows[-1], "used_gb")
stress = sum(1 for r in rows if int(r["pressure"]) >= 2)
swapouts = sum(1 for r in rows if int(r["swapout"]) == 1)
orange_red = sum(1 for r in rows if r["band"] in ("ORANGE", "RED"))
max_pressure = max(int(r["pressure"]) for r in rows)
max_swap = max(f(r, "swap_gb") for r in rows)
actions = sum(int(r["actions"]) for r in rows)
fires = sum(1 for r in rows if r["band"] in ("ORANGE", "RED"))
high = max(f(r, "normal_high_gb") for r in rows)

print(f"  samples            : {len(rows)}")
print(f"  used  start -> peak->end : {f(rows[0],'used_gb'):.2f} -> {peak:.2f} -> {last:.2f} GB")
print(f"  swap peak          : {max_swap:.2f} GB")
print(f"  max pressure level : {max_pressure}  (>=2 samples: {stress})")
print(f"  swap-out samples   : {swapouts}")
print(f"  ORANGE/RED samples : {orange_red}   (band fires: {fires})")
print(f"  normal range high  : {high:.2f} GB   overshoot = {max(0.0, peak-high):+.2f} GB")
print(f"  enforce actions    : {actions} (observe mode, so none are executed)")

ok_stress = stress > 0 or swapouts > 0
ok_band = orange_red > 0
if ok_stress:
    print("  ok   kernel ground truth fired (pressure or swap-out)")
else:
    print("  note kernel stayed at normal pressure in this window")
if ok_band:
    print("  ok   the percentage rule reached ORANGE/RED")
else:
    print("  note band never left YELLOW (file cache absorbed the workload)")
sys.exit(0)
PY
SUMMARY_RC=$?

"$BIN/pw-eval" "$CSV" | sed 's/^/  /'
EVAL_RC=$?

echo
[ $SUMMARY_RC -eq 0 ] && pass "recording analysed" || fail "no samples recorded"
[ $EVAL_RC -eq 0 ] && pass "pw-eval produced a report" || fail "pw-eval failed"
[ -n "$FAILED" ] && finish 1
finish 0
