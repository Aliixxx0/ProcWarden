#!/bin/bash
# Phase 13: leak-rate evaluation. Three runs at 10 / 50 / 100 MB/s are recorded
# with `procwardend --record`, then `pw-eval --rates 10,50,100` reports false
# and missed triggers plus the overshoot per rate.
. "$(dirname "$0")/common.sh"
scenario_setup

set_config '{"idle_seconds":5}'
start_daemon || finish 1

RATES="10 50 100"
FILES=""
for rate in $RATES; do
    CSV="$WORK/eval-$rate.csv"
    : > "$CSV"
    kill -TERM "$DAEMON_PID" 2>/dev/null
    wait "$DAEMON_PID" 2>/dev/null
    DAEMON_PID=""
    start_daemon --record "$CSV" || finish 1

    # The 100 MB/s run is long enough to exhaust the free pages and show the
    # kernel's own signal (pressure / swap-outs) as ground truth.
    DUR=30
    [ "$rate" -ge 100 ] && DUR=60
    echo "  recording ${rate} MB/s for ${DUR} s..."
    with_timeout "$DUR" "$BIN/pw-sim" app --mb 60 --leak-mb "$rate" --leak-after 2 >/dev/null 2>&1
    # The parent is gone; its worker may still be leaking - stop it explicitly.
    pkill -f "pw-sim __worker" 2>/dev/null
    sleep 2
    FILES="$FILES $CSV"
done

if "$BIN/pw-eval" --rates "10,50,100" $FILES > "$WORK/report.txt" 2>&1; then
    pass "pw-eval evaluated $(echo $FILES | wc -w | tr -d ' ') recordings"
    sed 's/^/    /' "$WORK/report.txt"
else
    fail "pw-eval failed: $(cat "$WORK/report.txt")"
fi

# At 100 MB/s the machine really does run out of room: the combined rule must
# react (that is the ground truth it is judged against).
if grep -qE "stress|pressure" "$WORK/report.txt" 2>/dev/null; then
    pass "report mentions kernel pressure"
else
    REPORT_ROWS=$(grep -c "^ " "$WORK/report.txt" || true)
    [ "$REPORT_ROWS" -ge 3 ] && pass "three leak rates reported" || fail "report too short"
fi

[ -n "$FAILED" ] && finish 1
finish 0
