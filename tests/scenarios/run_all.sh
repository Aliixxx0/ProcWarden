#!/bin/bash
# Runs every Phase 13 scenario and reports a summary.
#   bash tests/scenarios/run_all.sh
set -u
cd "$(dirname "$0")"

BIN="${BIN:-$(cd ../../build/release/bin 2>/dev/null && pwd)}"
export BIN

total=0
failed=0
for scenario in [0-9][0-9]_*.sh; do
    [ -e "$scenario" ] || continue
    total=$((total + 1))
    echo "== $scenario"
    if bash "$scenario"; then
        echo "   PASS"
    else
        echo "   FAIL"
        failed=$((failed + 1))
    fi
    # Safety net: a scenario killed with -9 cannot run its own teardown, so
    # sweep only the daemons it started (their log lives under pw-scenario.*).
    pkill -f "${TMPDIR:-/tmp}/pw-scenario" 2>/dev/null
    pkill -f "${TMPDIR:-/tmp}/pw-fullscale" 2>/dev/null
    echo
done

echo "$((total - failed))/$total scenarios passed"
[ "$failed" -eq 0 ]
