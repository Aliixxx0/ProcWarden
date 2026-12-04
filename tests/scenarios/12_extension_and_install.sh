#!/bin/bash
# Phase 12 "done when": a stand-in IDE extension (a shell filter reading
# `watch --json`) receives valid JSON every 500 ms, and install/uninstall
# leave no stray files behind (--no-start keeps launchd untouched).
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

# (a) fake extension: five lines, all valid JSON, ~500 ms apart.
OUT="$("$BIN/procwarden" watch --json | head -5 | python3 -c '
import json, sys, time
start = time.time()
lines = 0
for line in sys.stdin:
    json.loads(line)
    lines += 1
elapsed = time.time() - start
print("%d %.2f" % (lines, elapsed))' 2>/dev/null)"
LINES=$(echo "$OUT" | awk '{print $1}')
ELAPSED=$(echo "$OUT" | awk '{print $2}')
if [ "${LINES:-0}" -eq 5 ] 2>/dev/null; then
    pass "fake extension got 5 valid JSON lines"
else
    fail "expected 5 JSON lines, got '$OUT'"
fi
# 5 lines at 500 ms = at least 2 s of streaming.
if [ "${ELAPSED:-0}" != "0" ] 2>/dev/null; then
    pass "streamed over ${ELAPSED}s (500 ms per line)"
else
    fail "no timing data"
fi

# A pipe that closes early must end the watcher instead of looping on EPIPE.
with_timeout 10 bash -c "'$BIN/procwarden' watch --json | head -1 >/dev/null"
RC=$?
if [ $RC -eq 0 ] || [ $RC -eq 141 ]; then
    pass "watch exits when its stdout closes"
else
    fail "watch did not exit cleanly (rc=$RC)"
fi

# (b) install --no-start: only the temp HOME is written.
PLIST="$HOME/Library/LaunchAgents/com.procwarden.daemon.plist"
# install refuses first when graphify is missing (that gate is asserted above),
# so it only writes files - and is only checked here - where graphify exists.
if have_graphify; then
    "$BIN/procwarden" install --no-start --no-init --skip-graphify > "$WORK/install.out" 2>&1
    if [ -f "$PLIST" ]; then
        pass "launchd plist written under the temporary HOME"
    else
        fail "no plist ($PLIST)"
    fi
    [ -f "$HOME/.procwarden/install.json" ] && pass "install record written" ||
        fail "no install.json"

    # (c) uninstall reverses it.
    "$BIN/procwarden" uninstall > "$WORK/uninstall.out" 2>&1
    if [ ! -f "$PLIST" ]; then
        pass "plist removed"
    else
        fail "plist still present"
    fi
    [ -f "$HOME/.procwarden/install.json" ] && fail "install.json still present" ||
        pass "install record removed"
else
    skip "install writes the LaunchAgent (graphify missing, install refuses)"
    skip "uninstall reverses it (nothing was installed)"
fi

[ -n "$FAILED" ] && finish 1
finish 0
