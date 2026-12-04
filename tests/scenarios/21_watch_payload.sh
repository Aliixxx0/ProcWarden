#!/bin/bash
# 21: the `set` keys for bands / ratios / swap-out / baselines (validate with
# exit 2, write, reach the daemon) and the lean `watch --json --no-procs`
# payload. `watch` without --json and `status --json` must not change.
. "$(dirname "$0")/common.sh"
scenario_setup

set_config '{}'
start_daemon || finish 1

# ------------------------------------------------------------ the set keys --
expect_ok() {  # expect_ok <label> <args...>
    local label=$1; shift
    local out rc
    out=$("$BIN/procwarden" set "$@" 2>&1)
    rc=$?
    if [ $rc -ne 0 ]; then
        fail "$label: rc=$rc out=$out"
    elif ! printf '%s' "$out" | grep -q "^ok"; then
        fail "$label: unexpected output $out"
    else
        pass "$label"
    fi
}
# A bad value must be refused *before* anything is written, with exit 2 and a
# message the user can act on (not a generic validation failure).
expect_reject2() {  # expect_reject2 <label> <args...>
    local label=$1; shift
    local out rc
    out=$("$BIN/procwarden" set "$@" 2>&1)
    rc=$?
    if [ $rc -eq 2 ] && printf '%s' "$out" | grep -q "^procwarden set:"; then
        pass "$label (exit $rc)"
    else
        fail "$label: rc=$rc out=$out"
    fi
}

expect_ok "band-worse 7 accepted" band-worse 7
expect_ok "band-better 25 accepted" band-better 25
expect_ok "ratio 3.5 accepted" ratio 3.5
expect_ok "ratio-hold 45 accepted" ratio-hold 45
expect_ok "swapout 4/12 accepted" swapout 4/12
expect_ok "baseline-days 30 accepted" baseline-days 30

expect_reject2 "band-worse 0 rejected" band-worse 0
expect_reject2 "band-worse 101 rejected" band-worse 101
expect_reject2 "band-better 0 rejected" band-better 0
expect_reject2 "band-better 101 rejected" band-better 101
expect_reject2 "ratio 0.5 rejected" ratio 0.5
expect_reject2 "ratio 11 rejected" ratio 11
expect_reject2 "ratio-hold 0 rejected" ratio-hold 0
expect_reject2 "ratio-hold 601 rejected" ratio-hold 601
expect_reject2 "swapout 21/30 rejected" swapout 21/30
expect_reject2 "swapout 4/21 rejected" swapout 4/21
expect_reject2 "swapout 10/5 rejected (hits > window)" swapout 10/5
expect_reject2 "baseline-days 0 rejected" baseline-days 0
expect_reject2 "baseline-days 366 rejected" baseline-days 366
expect_reject2 "swapout without a window rejected" swapout 5

# `set --help` must list every key it accepts.
HELP="$("$BIN/procwarden" set --help)"
for k in ram agents errors policy alerts range idle cleanup notify sample growth \
         grace budget-cap band-worse band-better ratio ratio-hold swapout baseline-days; do
    if printf '%s' "$HELP" | grep -q "set $k "; then
        pass "set usage lists '$k'"
    else
        fail "set usage is missing '$k'"
    fi
done

# The values land in the config, in both the human and the JSON view.
OUT="$("$BIN/procwarden" settings --json)"
echo "$OUT" | python3 -c 'import json,sys
d=json.load(sys.stdin)
assert d["band_worse_samples"]==7 and d["band_better_samples"]==25
assert abs(d["ratio_threshold"]-3.5)<1e-9 and d["ratio_hold_s"]==45
assert d["swapout_hits"]==4 and d["swapout_window"]==12
assert d["baseline_days"]==30' \
    && pass "settings --json carries every new key" || fail "settings --json: $OUT"

OUT="$("$BIN/procwarden" settings)"
if printf '%s' "$OUT" | grep -q "Decisions" &&
   printf '%s' "$OUT" | grep -q "band-worse" &&
   printf '%s' "$OUT" | grep -q "times usual" &&
   printf '%s' "$OUT" | grep -q "normal range looks"; then
    pass "settings shows a labelled Decisions section in plain language"
else
    fail "settings output missing the Decisions section: $OUT"
fi

# The daemon really reloaded: one `settings ... reloaded` log line per set.
RELOADS=$(grep -c "settings.*reloaded" "$LOG")
if [ "$RELOADS" -ge 6 ]; then
    pass "daemon logged $RELOADS settings reloads"
else
    fail "daemon logged only $RELOADS reloads (want >= 6) in $LOG"
fi

# ------------------------------------------------- watch --json --no-procs --
FULL="$(with_timeout 3 "$BIN/procwarden" watch --json --once)"
LEAN="$(with_timeout 3 "$BIN/procwarden" watch --json --no-procs --once)"
python3 - "$FULL" "$LEAN" <<'PY' && pass "watch --json --no-procs drops only the rows" \
    || fail "payload mismatch: full=${#FULL} lean=${#LEAN}"
import json, sys
full, lean = sys.argv[1], sys.argv[2]
f, l = json.loads(full), json.loads(lean)
assert f.get("schema") == 1 and isinstance(f.get("procs"), list)
assert l["procs"] == [], "suppressed procs must be present but empty"
for key in ("ram", "sessions", "chart", "band", "normal", "cleanup", "escaped"):
    assert key in l, key
assert len(lean) <= len(full)
if f["procs"]:
    assert len(lean) < len(full), "rows are what make the line big"
PY

# Without --json there is nothing to suppress: readable refusal, exit 2.
OUT="$(with_timeout 3 "$BIN/procwarden" watch --no-procs --once 2>&1)"
RC=$?
if [ $RC -eq 2 ] && printf '%s' "$OUT" | grep -q -- "--no-procs only makes sense with --json"; then
    pass "--no-procs without --json is refused (exit $RC)"
else
    fail "--no-procs without --json: rc=$RC out=$OUT"
fi

# The human dashboard and status --json keep their full behaviour.
OUT="$(with_timeout 3 "$BIN/procwarden" watch --once)"
RC=$?
if [ $RC -eq 0 ] && printf '%s' "$OUT" | grep -q "ProcWarden LIVE"; then
    pass "watch without --json is unchanged (exit 0)"
else
    fail "dashboard watch: rc=$RC out=$OUT"
fi
OUT="$("$BIN/procwarden" status --json)"
echo "$OUT" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert isinstance(d.get("procs"), list) and d.get("schema")==1' \
    && pass "status --json still carries the full stream" || fail "status --json: $OUT"

[ -n "$FAILED" ] && finish 1
finish 0
