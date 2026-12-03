#!/bin/bash
# Phase 13: a daemon restart must restore every session from the registry and
# re-adopt its members by pid+start-time; the launcher keeps running.
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

run_in_session --phase Test -- "$BIN/pw-sim" agent --phase Test --mb 70
sleep 4
LINE="$(watch_json)"
SID="$(json_get "$LINE" 'max(s["id"] for s in d["sessions"])' 2>/dev/null)"
[ -n "$SID" ] || { fail "no session before restart"; finish 1; }
BEFORE="$(session_members "$SID")"

stop_daemon
sleep 1
start_daemon || finish 1
sleep 3

LINE="$(watch_json)"
AFTER="$(json_get "$LINE" "[s['members'] for s in d['sessions'] if s['id']==$SID][0]" 2>/dev/null)"
if [ -n "$AFTER" ] && [ "$AFTER" -gt 0 ] 2>/dev/null; then
    pass "session $SID restored with $AFTER members (was $BEFORE)"
else
    fail "session $SID not restored after restart (got '$AFTER')"
fi

STATE="$(session_state "$SID")"
if [ "$STATE" = "active" ]; then
    pass "restored session is active"
else
    fail "expected active, got '$STATE'"
fi

if kill -0 "$RUN_PID" 2>/dev/null; then
    pass "launcher survived the daemon restart"
else
    fail "launcher died during restart"
fi

grep -q "monitoring 1 restored sessions" "$LOG" && pass "startup logged the restore" ||
    fail "restore not logged"

[ -n "$FAILED" ] && finish 1
finish 0
