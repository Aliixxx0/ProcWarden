#!/bin/bash
# Phase 13: killing the launcher with SIGKILL must surface as OWNER_LOST
# within a second (on-detach stop) or DETACHED (on-detach keep), never as a
# silent clean exit.
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

# (a) on-detach stop -> OWNER_LOST
run_in_session --on-detach stop --phase Test -- "$BIN/pw-sim" agent --phase Test --mb 80
sleep 4
LINE="$(watch_json)"
SID="$(json_get "$LINE" 'max(s["id"] for s in d["sessions"])' 2>/dev/null)"
[ -n "$SID" ] || { fail "no session"; finish 1; }

kill -9 "$RUN_PID"
RUN_PID=""
sleep 1.5
STATE="$(session_state "$SID")"
if [ "$STATE" = "owner_lost" ]; then
    pass "SIGKILL of launcher -> owner_lost in 1.5 s"
else
    fail "expected owner_lost, got '$STATE'"
fi
"$BIN/procwarden" ctl kill "$SID" --confirm >/dev/null 2>&1

# (b) on-detach keep (default) -> DETACHED, workload left alone
run_in_session --phase Build -- "$BIN/pw-sim" agent --phase Build --mb 60
sleep 4
LINE="$(watch_json)"
SID2="$(json_get "$LINE" 'max(s["id"] for s in d["sessions"])' 2>/dev/null)"
[ -n "$SID2" ] || { fail "second session missing"; finish 1; }
kill -9 "$RUN_PID"
RUN_PID=""
sleep 1.5
STATE2="$(session_state "$SID2")"
if [ "$STATE2" = "detached" ]; then
    pass "keep policy keeps session $SID2 detached"
else
    fail "expected detached, got '$STATE2'"
fi
"$BIN/procwarden" ctl kill "$SID2" --confirm >/dev/null 2>&1
sleep 1

[ -n "$FAILED" ] && finish 1
finish 0
