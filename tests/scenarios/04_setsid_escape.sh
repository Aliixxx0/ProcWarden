#!/bin/bash
# Phase 13: a setsid() escape must still be tracked. The escapee leaves the
# session process group, but it keeps the PW_SESSION tag, so membership adopts
# it and marks it escaped (and never signals it by group).
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

run_in_session --phase Build -- "$BIN/pw-sim" agent --phase Build --mb 60 --escape
sleep 5

ESC="$(json_field 'd["escaped"]')"
if [ -n "$ESC" ] && [ "$ESC" -ge 1 ] 2>/dev/null; then
    pass "escapee caught: $ESC escaped process(es) tracked"
else
    fail "no escaped process reported (got '$ESC')"
fi

SID="$(active_session_id)"
if [ -n "$SID" ] && [ "$(session_members "$SID")" -gt 1 ] 2>/dev/null; then
    pass "escapee still counted as a member of session $SID"
else
    fail "escapee dropped from the session"
fi

# The escapee called setsid(), so its process group is its own pid: it can no
# longer be signalled with kill(-pgid) - only the per-pid path must be used.
EPID="$(json_field "[p['pid'] for p in d['procs'] if p['escaped']][0]")"
if [ -n "$EPID" ]; then
    EPG="$(ps -o pgid= -p "$EPID" 2>/dev/null | tr -d ' ')"
    if [ "$EPG" = "$EPID" ]; then
        pass "escapee $EPID runs in its own session (pgid $EPG)"
    else
        fail "expected setsid group, got pgid '$EPG'"
    fi
else
    fail "escaped pid not in the status table"
fi

[ -n "$FAILED" ] && finish 1
finish 0
