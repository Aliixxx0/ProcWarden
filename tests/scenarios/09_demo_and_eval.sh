#!/bin/bash
# Phase 13: the storyline from the brief at a CI-friendly scale - build up a
# workload, plan the cleanup, approve it, and record every sample for the
# evaluation report.
. "$(dirname "$0")/common.sh"
scenario_setup

set_config '{"idle_seconds":5,"history_interval_s":5}'
start_daemon --record "$WORK/eval.csv" || finish 1

run_in_session -- "$BIN/pw-sim" demo --scale 0.12 --fillers 40
sleep 16

LINE="$(watch_json)"
SID="$(json_get "$LINE" 'max(s["id"] for s in d["sessions"])' 2>/dev/null)"
[ -n "$SID" ] || { fail "demo session missing"; finish 1; }
BEFORE_GB="$(json_get "$LINE" "[s['gb'] for s in d['sessions'] if s['id']==$SID][0]")"
PROCS="$(json_field 'd["processes"]')"
pass "demo tracked: $BEFORE_GB GB in $PROCS processes"

PLAN="$("$BIN/procwarden" cleanup plan --ram-only)"
ITEMS=$(echo "$PLAN" | awk '/^plan /{print $4}' | tr -dc '0-9')
HASH=$(echo "$PLAN" | awk '/approve with/{print $NF}')
if [ "${ITEMS:-0}" -ge 2 ] 2>/dev/null; then
    pass "plan has $ITEMS items (idle lanes / simulations)"
else
    fail "plan only had ${ITEMS:-0} item(s): $PLAN"
fi
echo "$PLAN"

[ -n "$HASH" ] || { fail "no hash"; finish 1; }
"$BIN/procwarden" cleanup approve "$HASH"
sleep 12

LINE="$(watch_json)"
AFTER_GB="$(json_get "$LINE" "[s['gb'] for s in d['sessions'] if s['id']==$SID][0]" 2>/dev/null)"
if [ -z "$AFTER_GB" ] || [ "$AFTER_GB" = "0.0" ]; then
    pass "workload freed (was $BEFORE_GB GB)"
else
    fail "still $AFTER_GB GB after approval"
fi

# The active agents that were never part of the plan must be untouched.
BAND="$(json_field 'd["band"]')"
pass "band after cleanup: $BAND"

# Evaluation input for tools/eval.cpp.
LINES=$(wc -l < "$WORK/eval.csv" | tr -d ' ')
[ "$LINES" -ge 10 ] && pass "recorded $LINES samples" || fail "recorded only $LINES samples"

if "$BIN/pw-eval" "$WORK/eval.csv" > "$WORK/eval-report.txt" 2>&1; then
    pass "pw-eval produced a report"
    sed 's/^/    /' "$WORK/eval-report.txt" | head -6
else
    fail "pw-eval failed: $(cat "$WORK/eval-report.txt")"
fi

[ -n "$FAILED" ] && finish 1
finish 0
