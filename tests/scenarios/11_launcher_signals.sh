#!/bin/bash
# Phase 5 "done when": Ctrl+C (SIGINT) stops the whole process group, and an
# exec failure is reported cleanly instead of looking like a crash.
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

# (a) exec failure: 127 plus a readable message, never a silent exit.
OUT="$("$BIN/procwarden" run --project "$PROJECT" -- /definitely/not/a/command 2>&1)"
RC=$?
if [ $RC -eq 127 ]; then
    pass "exec failure exits 127"
else
    fail "expected 127, got $RC ($OUT)"
fi
case "$OUT" in
    *"cannot exec"*) pass "exec failure is explained ($OUT)" ;;
    *) fail "no exec message ($OUT)" ;;
esac

# (b) Ctrl+C stops the launcher *and* the group it started.
run_in_session --phase Test -- "$BIN/pw-sim" agent --phase Test --mb 60
sleep 4
SID="$(active_session_id)"
[ -n "$SID" ] || { fail "no session"; finish 1; }
PGID="$(json_field "[p['pgid'] for p in d['procs'] if p['sess_id']==$SID][0]")"
[ -n "$PGID" ] || { fail "no process group"; finish 1; }

kill -INT "$RUN_PID"
wait "$RUN_PID"
RC=$?
RUN_PID=""
# The launcher exits with the workload's code: 0 when the sim shut down
# cleanly on SIGINT, 130 if it died from the signal.
if [ $RC -eq 0 ] || [ $RC -eq 130 ]; then
    pass "launcher exited with the workload's code ($RC)"
else
    fail "unexpected exit code $RC"
fi

sleep 1
if ps -o pgid= -ax | grep -q "^ *$PGID$"; then
    fail "process group $PGID survived SIGINT"
else
    pass "whole process group $PGID stopped"
fi

if [ "$(session_members "$SID")" = "0" ] || [ -z "$(session_members "$SID")" ]; then
    pass "session $SID released"
else
    fail "session still has members"
fi

[ -n "$FAILED" ] && finish 1
finish 0
