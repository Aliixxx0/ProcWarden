#!/bin/bash
# Phase 11/13: cleanup approval flow. The plan is a hash token; a wrong or
# stale hash is rejected, and only the approved plan runs.
. "$(dirname "$0")/common.sh"
scenario_setup

set_config '{"idle_seconds":5}'
start_daemon || finish 1

run_in_session --phase Test -- "$BIN/pw-sim" agent --phase Test --mb 150
sleep 10

LINE="$(watch_json)"
SID="$(json_get "$LINE" 'max(s["id"] for s in d["sessions"])' 2>/dev/null)"
[ -n "$SID" ] || { fail "no session"; finish 1; }
MEMBERS="$(session_members "$SID")"

PLAN="$("$BIN/procwarden" cleanup plan --ram-only)"
case "$PLAN" in
    *"approve with:"*) pass "plan produced an approval token" ;;
    *) fail "no approval token ($PLAN)" ;;
esac
ITEMS=$(echo "$PLAN" | awk '/^plan /{print $4}' | tr -dc '0-9')
[ "${ITEMS:-0}" -ge 1 ] 2>/dev/null && pass "plan has $ITEMS item(s)" || fail "plan has no items"
HASH=$(echo "$PLAN" | awk '/approve with/{print $NF}')
[ -n "$HASH" ] || { fail "no hash in plan output"; finish 1; }

# (a) wrong hash must be refused
OUT="$("$BIN/procwarden" cleanup apply 0123456789abcdef 2>&1)"
RC=$?
if [ $RC -ne 0 ] && echo "$OUT" | grep -qi "replanned\|plan changed"; then
    pass "wrong hash refused: $OUT"
else
    fail "wrong hash accepted (rc=$RC, $OUT)"
fi

# (b) the real hash must run and free the idle lane (`approve` from the brief)
OUT="$("$BIN/procwarden" cleanup approve "$HASH" 2>&1)"
RC=$?
if [ $RC -eq 0 ]; then
    pass "approved plan accepted ($HASH)"
else
    fail "approval rejected (rc=$RC, $OUT)"
fi

sleep 8
AFTER="$(session_members "$SID")"
if [ -z "$AFTER" ] || [ "$AFTER" = "0" ]; then
    pass "idle lane freed (was $MEMBERS members)"
else
    fail "still $AFTER members after cleanup"
fi

grep -q "freed" "$LOG" && pass "cleanup reported the freed estimate" ||
    fail "no freed estimate in the log"

[ -n "$FAILED" ] && finish 1
finish 0
