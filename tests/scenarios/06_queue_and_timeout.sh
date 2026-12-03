#!/bin/bash
# Phase 13: admission queue. With max_active_sessions=1 a second run is queued;
# it exits 75 when --wait expires and 130 when interrupted while queued.
. "$(dirname "$0")/common.sh"
scenario_setup

set_config '{"max_active_sessions":1}'
start_daemon || finish 1

# Session A holds the only slot.
run_in_session --wait 300 -- "$BIN/pw-sim" agent --phase Plan --mb 60
sleep 4
A="$(active_session_id)"
[ -n "$A" ] || { fail "session A not admitted"; finish 1; }

# (a) --wait 3 -> exit 75 with a queue message
OUT="$("$BIN/procwarden" run --project "$PROJECT" --wait 3 -- \
      "$BIN/pw-sim" agent --phase Build --mb 60 2>&1)"
RC=$?
if [ $RC -eq 75 ]; then
    pass "queued run exited 75 when the wait expired"
else
    fail "expected 75, got $RC ($OUT)"
fi
case "$OUT" in
    *queued*) pass "user was told it is queued" ;;
    *) fail "no queue message ($OUT)" ;;
esac

# (b) Ctrl+C while queued -> CANCEL sent, exit 130
"$BIN/procwarden" run --project "$PROJECT" --wait forever -- \
    "$BIN/pw-sim" agent --phase Build --mb 60 >/dev/null 2>&1 &
QUEUED=$!
sleep 2
kill -INT "$QUEUED"
wait "$QUEUED"
RC=$?
if [ $RC -eq 130 ]; then
    pass "interrupt while queued exited 130"
else
    fail "expected 130, got $RC"
fi

# The daemon must not still hold the cancelled launcher in its queue.
if grep -q "cancel" "$LOG"; then
    pass "CANCEL logged by the daemon"
else
    fail "CANCEL not logged"
fi

[ -n "$FAILED" ] && finish 1
finish 0
