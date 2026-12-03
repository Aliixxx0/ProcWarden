#!/bin/bash
# Verify actual process state, not merely acknowledgement of the command.
. "$(dirname "$0")/common.sh"
scenario_setup
start_daemon || finish 1
run_in_session --pausable --phase Test -- /bin/sleep 120
sleep 4
SID="$(active_session_id)"
[ -n "$SID" ] || { fail "no session"; finish 1; }
PID="$(json_field "[p['pid'] for p in d['procs'] if p['sess_id']==$SID][0]")"
[ -n "$PID" ] || { fail "no managed process"; finish 1; }
state() { ps -o state= -p "$PID" | tr -d ' '; }
wait_state() {
    local wanted="$1" s
    for _ in $(seq 1 40); do
        s="$(state)"
        if [ "$wanted" = stopped ]; then
            [[ "$s" == T* ]] && return 0
        else
            [[ -n "$s" && "$s" != T* && "$s" != Z* ]] && return 0
        fi
        sleep 0.25
    done
    return 1
}
if "$BIN/procwarden" ctl pause "$SID" && wait_state stopped; then
    pass "SIGSTOP changed process state to stopped"
else
    fail "process did not stop"
fi
if "$BIN/procwarden" ctl resume "$SID" && wait_state running; then
    pass "SIGCONT resumed the process"
else
    fail "process did not resume"
fi
# Ensure the test-owned workload is not left stopped on failure.
kill -CONT "$PID" 2>/dev/null || true
if [ -n "$FAILED" ]; then finish 1; fi
finish 0
