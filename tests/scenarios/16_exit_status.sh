#!/bin/bash
# A managed workload's nonzero exit status must reach the caller.
. "$(dirname "$0")/common.sh"
scenario_setup
start_daemon || finish 1
"$BIN/procwarden" run --project "$PROJECT" -- /bin/sh -c 'exit 42'
RC=$?
if [ "$RC" -eq 42 ]; then
    pass "managed workload exit status 42 preserved"
else
    fail "expected exit 42, got $RC"
fi
"$BIN/procwarden" run --project "$PROJECT" -- /bin/sh -c 'exit 0'
RC=$?
if [ "$RC" -eq 0 ]; then
    pass "next managed workload exited successfully"
else
    fail "expected exit 0, got $RC"
fi
if [ -n "$FAILED" ]; then finish 1; fi
finish 0
