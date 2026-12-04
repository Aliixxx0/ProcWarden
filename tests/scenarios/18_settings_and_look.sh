#!/bin/bash
# Production settings + terminal look + the graphify prerequisite.
#
#   procwarden settings / set  - ram capacity, agent count, error verbosity, policy
#   --color=always|never|NO_COLOR - two looks: settings (cool) vs live (band)
#   procwarden install         - refuses to run without graphify installed
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

# ---------------------------------------------------------------- defaults --
check() {  # check <python-expr over the settings> <expected> <label>
    local got
    got=$("$BIN/procwarden" settings --json | python3 -c \
        "import json,sys; d=json.load(sys.stdin); print($1)")
    if [ "$got" = "$2" ]; then pass "$3"; else fail "$3 (got '$got', want '$2')"; fi
}
check 'd["max_active_sessions"]' 4 "defaults: 4 agents allowed"
check 'd["ram_gb"]' 0.0 "defaults: RAM capacity is auto"
check 'd["errors"]' normal "defaults: normal verbosity"
check 'd["enforce"]' False "defaults: observe policy"

# ---------------------------------------------------------------- set them --
OUT="$("$BIN/procwarden" set agents 2)"
case "$OUT" in
    *"ok  agents = 2"*"daemon reloaded"*) pass "set agents 2 is confirmed and reloaded" ;;
    *) fail "set agents 2 output: $OUT" ;;
esac
grep -q "reloaded (observe, agents 2" "$LOG" && pass "daemon logged the reload" ||
    fail "daemon did not log the reload"

check 'd["max_active_sessions"]' 2 "agents is now 2"

OUT="$("$BIN/procwarden" set ram 8G)"
case "$OUT" in
    *"ok  ram = 8.0 GB"*"(was auto)"*) pass "set ram 8G shows the old value too" ;;
    *) fail "set ram 8G output: $OUT" ;;
esac
# The capacity must reach the numbers the user sees (percent of RAM). The
# daemon publishes it on its next sample, hence the pause.
sleep 2
TOTAL=$(with_timeout 3 "$BIN/procwarden" status --json | python3 -c \
    'import json,sys; print(int(json.load(sys.stdin)["total"]))')
if [ "$TOTAL" = "$((8 * 1024 * 1024 * 1024))" ]; then
    pass "status now measures against 8 GiB"
else
    fail "status total = $TOTAL (expected 8 GiB)"
fi

"$BIN/procwarden" set policy enforce >/dev/null
sleep 2
ENF=$(with_timeout 3 "$BIN/procwarden" watch --json | tail -1 | python3 -c \
    'import json,sys; print(json.load(sys.stdin)["enforce"])')
[ "$ENF" = "True" ] && pass "set policy enforce turned enforcement on" ||
    fail "enforce flag is $ENF"

"$BIN/procwarden" set ram auto >/dev/null
sleep 2
# The runner may have 7 GB rather than 16, and sysctl is not guaranteed to be
# on PATH: compare the published capacity with the CLI's own auto-detection
# (settings --json .detected, which reads hw.memsize), within 1 MB.
TOTAL=$(with_timeout 3 "$BIN/procwarden" status --json | python3 -c \
    'import json,sys; print(json.load(sys.stdin)["total"])')
REAL=$("$BIN/procwarden" settings --json | python3 -c \
    'import json,sys; print(int(round(json.load(sys.stdin)["detected"]["ram_gb"]*1073741824)))')
DIFF=$(( TOTAL > REAL ? TOTAL - REAL : REAL - TOTAL ))
if [ -n "$TOTAL" ] && [ "$DIFF" -lt 1048576 ]; then
    pass "set ram auto detects the real capacity again ($REAL bytes)"
else
    fail "capacity did not come back (total=$TOTAL, detected=$REAL)"
fi

# ------------------------------------------------------------- bad values --
expect_rejected() {  # expect_rejected <label> <args...>
    local label=$1; shift
    local out rc
    out=$("$BIN/procwarden" set "$@" 2>&1)
    rc=$?
    if [ $rc -ne 0 ] && [ -n "$out" ]; then
        pass "$label (exit $rc, readable message)"
    else
        fail "$label: rc=$rc out=$out"
    fi
}
expect_rejected "agents 99 is rejected" agents 99
expect_rejected "ram banana is rejected" ram banana
expect_rejected "policy sometimes is rejected" policy sometimes
expect_rejected "unknown setting is rejected" frobnicate 1

# ------------------------------------------------------------------ colours --
escapes() { printf '%s' "$1" | grep -c $'\033\[' || true; }
COLORED=$("$BIN/procwarden" --color=always status)
PLAIN=$("$BIN/procwarden" --no-color status)
NOCOLOR=$(NO_COLOR=1 "$BIN/procwarden" status)
[ "$(escapes "$COLORED")" -gt 0 ] && pass "--color=always paints the live line" ||
    fail "no ANSI in --color=always output"
[ "$(escapes "$PLAIN")" -eq 0 ] && pass "--no-color stays plain" ||
    fail "--no-color still emits ANSI"
[ "$(escapes "$NOCOLOR")" -eq 0 ] && pass "NO_COLOR is honoured" ||
    fail "NO_COLOR ignored"

# The live look shows RAM as a percent, a bar and a number, plus the chart.
LIVE=$("$BIN/procwarden" --color=always watch | head -8)
for want in "RAM" "%" "GiB" "SWAP" "CACHE" "capacity auto-detected"; do
    case "$LIVE" in
        *"$want"*) pass "live view shows '$want'" ;;
        *) fail "live view is missing '$want'" ;;
    esac
done

SETTINGS_LOOK=$("$BIN/procwarden" --color=always settings | head -6)
case "$SETTINGS_LOOK" in
    *"ProcWarden settings"*"Capacity"*) pass "settings has its own look" ;;
    *) fail "settings look: $SETTINGS_LOOK" ;;
esac

# --------------------------------------------------------------- graphify ----
# install --skip-graphify must refuse when the graphify library is missing
# (the default auto-installs it; --skip-graphify keeps the explicit gate).
mkdir -p "$WORK/nobin"
OUT="$(PATH="$WORK/nobin" "$BIN/procwarden" install --skip-graphify 2>&1)"
RC=$?
if [ $RC -ne 0 ] && echo "$OUT" | grep -qi "graphify must be installed first"; then
    pass "install refuses without graphify (exit $RC)"
else
    fail "install without graphify: rc=$RC out=$OUT"
fi

# ...and it tells you how to fix it.
echo "$OUT" | grep -q "pip install graphify" &&
    pass "the refusal explains how to install graphify" ||
    fail "no instructions in: $OUT"

# With graphify present it gets further (we stop before touching launchd).
if have_graphify; then
    OUT="$("$BIN/procwarden" install --no-start --no-init --skip-graphify 2>&1)"
    case "$OUT" in
        *"graphify library: found on PATH"*) pass "checklist reports graphify as found" ;;
        *) fail "checklist without graphify line: $OUT" ;;
    esac
else
    skip "checklist reports graphify (not installed on this machine)"
fi

[ -n "$FAILED" ] && finish 1
finish 0
