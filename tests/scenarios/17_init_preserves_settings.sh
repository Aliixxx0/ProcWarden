#!/bin/bash
# Initialization should preserve project settings and unrelated ignore rules.
. "$(dirname "$0")/common.sh"
scenario_setup
printf 'build/\n' > "$PROJECT/.gitignore"
"$BIN/procwarden" init --project "$PROJECT" --storage local || finish 1
SETTINGS="$PROJECT/.procwarden/settings.json"
[ -f "$SETTINGS" ] || { fail "settings missing"; finish 1; }
printf '{"sample_interval_ms":1500}\n' > "$SETTINGS"
cp "$SETTINGS" "$WORK/expected.json"
"$BIN/procwarden" init --project "$PROJECT" || finish 1
if cmp -s "$SETTINGS" "$WORK/expected.json"; then
    pass "reinitialization preserved custom settings"
else
    fail "settings overwritten"
fi
if grep -Fxq 'build/' "$PROJECT/.gitignore" && grep -Fxq '.procwarden/' "$PROJECT/.gitignore"; then
    pass "existing ignore rule and local privacy rule preserved"
else
    fail "missing gitignore rule"
fi
if [ -n "$FAILED" ]; then finish 1; fi
finish 0
