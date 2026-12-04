#!/bin/bash
# Phase 13: the share of escapes the daemon catches. `pw-sim ... --escape-count 5`
# forks five workers, each of which calls setsid() and leaves the session
# process group. The daemon must report all five as escaped, and `pw-eval`
# must print a caught share of 100% against the truth file written here.
. "$(dirname "$0")/common.sh"
scenario_setup

TRUTH=5
CSV="$WORK/escape-share.csv"
: > "$CSV"

set_config '{"idle_seconds":5}'
start_daemon --record "$CSV" || finish 1

run_in_session -- "$BIN/pw-sim" agent --phase Build --mb 60 --escape-count "$TRUTH"

# Poll the status table until every escapee has been adopted and flagged.
# watch_json takes up to 3 s per read (watch --json never ends), so 15 rounds
# bound the wait at about a minute.
ESC=0
for _ in $(seq 1 15); do
    sleep 1
    ESC="$(json_field 'd["escaped"]' 2>/dev/null)"
    [ "${ESC:-0}" -ge "$TRUTH" ] 2>/dev/null && break
done
if [ "${ESC:-0}" -ge "$TRUTH" ] 2>/dev/null; then
    pass "status table reports escaped == $ESC"
else
    fail "expected $TRUTH escaped processes, status table reports '$ESC'"
fi

# Let the recorder write at least one more sample that still carries the full
# count: pw-eval takes the maximum `escaped` column over the recording.
sleep 3

printf '%s\n' "$TRUTH" > "${CSV%.csv}.escapes"

if OUT="$(with_timeout 30 "$BIN/pw-eval" "$CSV" 2>&1)"; then
    pass "pw-eval evaluated the recording"
    printf '%s\n' "$OUT" | sed 's/^/    /'
else
    fail "pw-eval failed: $OUT"
fi

# The escapes column is the last field of the row for this recording; the
# file name is truncated to its last 27 characters, so match on the tail.
SHARE="$(printf '%s\n' "$OUT" | awk 'index($1, "escape-share.csv") {print $NF}')"
if [ "$SHARE" = "100%" ]; then
    pass "escape share is 100%"
else
    fail "expected printed share 100%, got '$SHARE'"
fi

[ -n "$FAILED" ] && finish 1
finish 0
