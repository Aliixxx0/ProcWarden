#!/bin/bash
# Phase 13: closing the terminal (SIGHUP) detaches the launcher instead of
# killing it: the launcher sends DETACHED, applies the policy and keeps
# reaping the workload it started.
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

run_in_session --phase Test -- "$BIN/pw-sim" agent --phase Test --mb 80
sleep 4

LINE="$(watch_json)"
SID="$(json_get "$LINE" 'max(s["id"] for s in d["sessions"])' 2>/dev/null)"
[ -n "$SID" ] || { fail "no session in status table"; finish 1; }

kill -HUP "$RUN_PID"
sleep 2

STATE="$(session_state "$SID")"
if [ "$STATE" = "detached" ]; then
    pass "SIGHUP put session $SID into detached"
else
    fail "expected detached, got '$STATE'"
fi

if kill -0 "$RUN_PID" 2>/dev/null; then
    pass "launcher kept running to reap"
else
    fail "launcher exited on SIGHUP"
fi

# The workload is still alive and owned.
if [ "$(session_members "$SID")" -gt 0 ] 2>/dev/null; then
    pass "workload still tracked after detach"
else
    fail "workload lost after detach"
fi

[ -n "$FAILED" ] && finish 1
finish 0
