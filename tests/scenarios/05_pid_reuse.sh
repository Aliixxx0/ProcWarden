#!/bin/bash
# Phase 13 / safety invariant 1 and 2: never act on a process that is not
# registered, and re-check (pid, start time) before every signal. A pid that
# is not part of a session must be refused even when a numeric target that
# looks like a session id is passed.
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

# An unrelated, unmanaged process.
sleep 300 &
UNMANAGED=$!
sleep 1

OUT="$("$BIN/procwarden" ctl kill "pid:$UNMANAGED" --confirm 2>&1)"
RC=$?
if [ $RC -ne 0 ] && echo "$OUT" | grep -qi "unknown session"; then
    pass "unmanaged pid refused by the daemon ($OUT)"
else
    fail "unmanaged pid was accepted (rc=$RC, $OUT)"
fi

if kill -0 "$UNMANAGED" 2>/dev/null; then
    pass "unmanaged process still alive"
else
    fail "unmanaged process was signalled"
fi
kill "$UNMANAGED" 2>/dev/null
wait "$UNMANAGED" 2>/dev/null

# Registered work is acted on: a tracked session can be killed by pid.
run_in_session --phase Test -- "$BIN/pw-sim" agent --phase Test --mb 50
sleep 4
SID="$(active_session_id)"
ROOT="$(json_field "[p['pid'] for p in d['procs'] if p['sess_id']==$SID][0]")"
[ -n "$ROOT" ] || { fail "no managed process to test"; finish 1; }

"$BIN/procwarden" ctl kill "pid:$ROOT" --confirm >/dev/null 2>&1
sleep 2
MEMBERS="$(session_members "$SID")"
if [ "$MEMBERS" = "0" ] || [ -z "$MEMBERS" ]; then
    pass "registered pid resolved to session $SID and was terminated"
else
    fail "session $SID still has $MEMBERS members"
fi

# Identity: once the member is gone, its pid resolves to no session, so a
# stale target is refused instead of signalling whatever reused the pid.
OUT2="$("$BIN/procwarden" ctl kill "pid:$ROOT" --confirm 2>&1)"
RC2=$?
if [ $RC2 -ne 0 ]; then
    pass "stale target refused ($OUT2)"
else
    fail "stale target was accepted"
fi

[ -n "$FAILED" ] && finish 1
finish 0
