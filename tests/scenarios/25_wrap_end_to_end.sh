#!/bin/bash
# The "every session" wrapper, end to end: a fake agent launched through the
# sourced wrapper really runs via `procwarden run`, so the daemon tracks it.
# Deterministic - no network, no graphify, no brew - so it always runs.
. "$(dirname "$0")/common.sh"
scenario_setup

start_daemon || finish 1

mkdir -p "$WORK/agents"
cat > "$WORK/agents/claude" <<AGENT
#!/bin/bash
echo started > "$WORK/claude-marker"
sleep 30
AGENT
chmod +x "$WORK/agents/claude"

# The wrapper resolves both `procwarden` and the fake `claude` on PATH.
export PATH="$BIN:$WORK/agents:$PATH"

"$BIN/procwarden" setup --mode every --agents claude >/dev/null 2>&1
[ -f "$HOME/.procwarden/wrap.sh" ] || { fail "no wrap.sh"; finish 1; }

# Source the wrapper the way a new shell would, then launch the fake agent.
. "$HOME/.procwarden/wrap.sh"
claude &
JOB=$!

# Give the launcher time to register and the daemon a sample to publish.
sleep 3
[ -f "$WORK/claude-marker" ] && pass "the wrapper actually launched the agent" ||
    fail "agent did not start"

ID="$(active_session_id)"
if [ -n "$ID" ] && [ "$ID" -gt 0 ] 2>/dev/null; then
    pass "the daemon tracked the wrapped launch as session $ID"
else
    fail "no session tracked (active_session_id='$ID')"
fi

kill -TERM "$JOB" 2>/dev/null
wait "$JOB" 2>/dev/null
pkill -f "$WORK/agents/claude" 2>/dev/null
stop_daemon

[ -n "$FAILED" ] && finish 1
finish 0
