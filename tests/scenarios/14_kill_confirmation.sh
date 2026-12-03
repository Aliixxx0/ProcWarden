#!/bin/bash
# Refusing an unconfirmed kill must leave registered work alive.
. "$(dirname "$0")/common.sh"
scenario_setup
start_daemon || finish 1
run_in_session --phase Test -- "$BIN/pw-sim" agent --phase Test --mb 40
sleep 4
SID="$(active_session_id)"
[ -n "$SID" ] || { fail "no session"; finish 1; }
OUT="$("$BIN/procwarden" ctl kill "$SID" 2>&1)"
RC=$?
if [ "$RC" -eq 2 ] && [[ "$OUT" == *"without --confirm"* ]]; then
    pass "kill without confirmation rejected"
else
    fail "unexpected response (rc=$RC, $OUT)"
fi
if [ "$(session_members "$SID")" -gt 0 ] && kill -0 "$RUN_PID" 2>/dev/null; then
    pass "registered workload remained alive"
else
    fail "session disappeared after refused kill"
fi
if [ -n "$FAILED" ]; then finish 1; fi
finish 0
