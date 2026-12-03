#!/bin/bash
# Phase 13 / safety invariant 6: observe mode is the default and the daemon
# only ever publishes WOULD actions until enforce is switched on.
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

ENF="$(json_field 'd["enforce"]')"
case "$ENF" in
    False|false) pass "observe mode is the default" ;;
    *) fail "default enforce flag is '$ENF'" ;;
esac

# Nothing is signalled in observe mode while a session runs.
run_in_session --phase Test -- "$BIN/pw-sim" agent --phase Test --mb 120
sleep 6
ENF="$(json_field 'd["enforce"]')"
case "$ENF" in
    False|false) pass "observe mode still on while a session is tracked" ;;
    *) fail "enforce flag flipped on its own" ;;
esac
if kill -0 "$RUN_PID" 2>/dev/null; then
    pass "no automatic action in observe mode"
else
    fail "session was stopped in observe mode"
fi

# Switching to enforce requires a settings change plus SIGHUP.
set_config '{"enforce":true}'
kill -HUP "$DAEMON_PID"
sleep 2
ENF="$(json_field 'd["enforce"]')"
case "$ENF" in
    True|true) pass "SIGHUP picked up enforce=true" ;;
    *) fail "enforce flag is '$ENF' after reload" ;;
esac

# And back to the safe default.
set_config '{"enforce":false}'
kill -HUP "$DAEMON_PID"
sleep 2
ENF="$(json_field 'd["enforce"]')"
case "$ENF" in
    False|false) pass "enforce=false restored" ;;
    *) fail "enforce flag is '$ENF' after reload" ;;
esac

grep -q "settings reloaded" "$LOG" && pass "settings reload logged" || fail "reload not logged"

[ -n "$FAILED" ] && finish 1
finish 0
