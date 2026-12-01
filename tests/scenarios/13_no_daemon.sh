#!/bin/bash
# A missing daemon must not silently start a managed workload.
. "$(dirname "$0")/common.sh"
scenario_setup

OUT="$("$BIN/procwarden" run --project "$PROJECT" -- /usr/bin/touch "$WORK/started" 2>&1)"
RC=$?
if [ "$RC" -eq 75 ] && [ ! -e "$WORK/started" ]; then
    pass "managed launch refused without a daemon; workload not started"
else
    fail "expected finish 75 and no workload (rc=$RC, $OUT)"
fi

"$BIN/procwarden" run --project "$PROJECT" --no-daemon -- /usr/bin/touch "$WORK/started"
RC=$?
if [ "$RC" -eq 0 ] && [ -f "$WORK/started" ]; then
    pass "explicit no-daemon fallback executed the workload"
else
    fail "untracked fallback failed (rc=$RC)"
fi
if [ -n "$FAILED" ]; then finish 1; fi
finish 0
