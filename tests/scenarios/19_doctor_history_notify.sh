#!/bin/bash
# doctor, history, the remaining `set` keys, `watch --once`, `cleanup plan
# --json` and the session name showing up in the stream.
. "$(dirname "$0")/common.sh"
scenario_setup

set_config '{"max_active_sessions":4}'
start_daemon || finish 1

# ------------------------------------------------------------------ doctor --
OUT="$("$BIN/procwarden" doctor)"
RC=$?
if [ $RC -eq 0 ] && echo "$OUT" | grep -q "daemon"; then
    pass "doctor passes while everything is running (exit 0)"
elif ! have_graphify && [ $RC -ne 0 ] && echo "$OUT" | grep -q "graphify"; then
    # No graphify on this machine: doctor must fail, and say why.
    pass "doctor fails and blames graphify (exit $RC)"
else
    fail "doctor rc=$RC out=$OUT"
fi
echo "$OUT" | grep -q "graphify library" && pass "doctor checks the graphify prerequisite" ||
    fail "doctor does not mention graphify"

# A different HOME means no daemon and no config: doctor must say so and fail.
OUT="$(HOME="$WORK/empty-home" "$BIN/procwarden" doctor 2>&1)"
RC=$?
if [ $RC -ne 0 ] && echo "$OUT" | grep -q "fail"; then
    pass "doctor fails loudly when the daemon is missing (exit $RC)"
else
    fail "doctor with no daemon: rc=$RC"
fi

JSON="$("$BIN/procwarden" doctor --json)"
# graphify may legitimately be the only failure on this machine.
echo "$JSON" | python3 -c 'import json,sys
d=json.load(sys.stdin)
fails=[c["check"] for c in d["checks"] if c["status"]=="fail"]
assert len(d["checks"])>=10 and all(f=="graphify library" for f in fails), fails' \
    && pass "doctor --json is machine readable" || fail "doctor --json: $JSON"

# ----------------------------------------------------------------- history --
# No history at all: a HOME the daemon has never written to.
OUT="$(HOME="$WORK/empty-home" "$BIN/procwarden" history 2>&1)"
RC=$?
[ $RC -ne 0 ] && echo "$OUT" | grep -q "no history yet" &&
    pass "history explains itself when there is none" ||
    fail "history with no data: rc=$RC out=$OUT"

mkdir -p "$HOME/.procwarden/history"
python3 - > "$HOME/.procwarden/history/$(date +%Y-%m-%d).jsonl" <<'PY'
import json, time, random
random.seed(3)
for i in range(240):
    t = time.time() - (240 - i) * 10
    print(json.dumps({"t": t, "used_gb": 8.0 + random.random() * 4,
                      "swap_gb": 2.0 + random.random() * 5}))
PY

OUT="$("$BIN/procwarden" --color=always history)"
RC=$?
if [ $RC -eq 0 ] && echo "$OUT" | grep -q "chart"; then
    pass "history draws the chart (exit 0)"
else
    fail "history rc=$RC out=$OUT"
fi

JSON="$("$BIN/procwarden" history --json)"
echo "$JSON" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["samples"]>=240 and d["files"]==1 and len(d["series"])>0' \
    && pass "history --json reports samples and the series" || fail "history --json: $JSON"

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
expect_reject() {  # expect_reject <label> <args...>
    local label=$1; shift
    local out rc
    out=$("$BIN/procwarden" set "$@" 2>&1)
    rc=$?
    if [ $rc -ne 0 ] && [ -n "$out" ]; then
        pass "$label (exit $rc)"
    else
        fail "$label: rc=$rc out=$out"
    fi
}

expect_ok "alerts quiet accepted" alerts quiet
expect_ok "range 4-8 accepted" range 4-8
expect_ok "idle 120 accepted" idle 120
expect_ok "notify on accepted" notify on
expect_ok "cleanup always-ask accepted" cleanup always-ask

expect_reject "alerts loud rejected" alerts loud
expect_reject "range 9-4 rejected" range 9-4
expect_reject "idle 0 rejected" idle 0
expect_reject "notify maybe rejected" notify maybe
expect_reject "cleanup off rejected" cleanup off

expect_ok "sample 500 accepted" sample 500
expect_ok "growth 4.5 accepted" growth 4.5
expect_ok "grace 10 accepted" grace 10
expect_ok "budget-cap 20 accepted" budget-cap 20
expect_reject "sample 50 rejected" sample 50
expect_reject "growth 0 rejected" growth 0
expect_reject "grace 0 rejected" grace 0
expect_reject "budget-cap 200 rejected" budget-cap 200

# The values really land in the config the daemon reads.
OUT="$("$BIN/procwarden" settings --json)"
echo "$OUT" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["alerts"]=="quiet" and d["notify"] is True and d["idle_seconds"]==120 and d["normal_range"]["low_gb"]==4.0' \
    && pass "settings --json reflects every new key" || fail "settings --json: $OUT"
echo "$OUT" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["sample_interval_ms"]==500 and d["grace_ms"]==10000 and d["budget_cap_percent"]==20 and abs(d["growth_mb_s"]-4.5)<1e-9' \
    && pass "the tuning keys land in the config too" || fail "tuning keys missing: $OUT"

# ---------------------------------------------------------- watch --once ----
LINES="$("$BIN/procwarden" watch --json --once)"
if [ "$(printf '%s' "$LINES" | wc -l | tr -d ' ')" -le 1 ] &&
   printf '%s' "$LINES" | grep -q '"schema":1'; then
    pass "watch --json --once prints one line with a schema version"
else
    fail "watch --once output: $LINES"
fi

# -------------------------------------------------------- cleanup plan json --
JSON="$("$BIN/procwarden" cleanup plan --ram-only --json)"
echo "$JSON" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert "hash" in d and "items" in d and "ram_gb" in d' \
    && pass "cleanup plan --json is machine readable" || fail "plan --json: $JSON"

# ------------------------------------------------- the session name reaches --
run_in_session --session review-bot -- "$BIN/pw-sim" agent --phase Review --mb 50
sleep 4
LINE="$(watch_json)"
NAME=$(echo "$LINE" | python3 -c 'import json,sys; d=json.load(sys.stdin); print(d["sessions"][-1]["name"] if d["sessions"] else "")' 2>/dev/null)
if [ "$NAME" = "review-bot" ]; then
    pass "--session NAME reaches the status stream"
else
    fail "session name in stream is '$NAME'"
fi

[ -n "$FAILED" ] && finish 1
finish 0
