#!/bin/bash
# Shared helpers for the Phase 13 scenario tests.
#
# Every scenario runs against a throw-away $HOME, so the developer's real
# ~/.procwarden (history, registry, settings) is never touched.

set -u

SCENARIO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN="${BIN:-$SCENARIO_DIR/../../build/release/bin}"
BIN="$(cd "$BIN" 2>/dev/null && pwd || echo "$BIN")"
[ -x "$BIN/procwardend" ] || { echo "build the binaries first: cmake --build --preset release" >&2; exit 2; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/pw-scenario.XXXXXX")"
export HOME="$WORK/home"
mkdir -p "$HOME"
LOG="$HOME/warden.log"
PROJECT="$WORK/project"
mkdir -p "$PROJECT"
DAEMON_PID=""
RUN_PID=""
FAILED=""

pass() { printf '  ok   %s\n' "$1"; }
fail() { printf '  FAIL %s\n' "$1"; FAILED="$1"; }

# json_get <json> <python expression over d>
json_get() {
  python3 -c 'import json,sys
d = json.loads(sys.argv[1])
print(eval(sys.argv[2], {"d": d}))' "$1" "$2"
}

start_daemon() {  # extra args are passed to procwardend
  "$BIN/procwardend" --log "$LOG" "$@" &
  DAEMON_PID=$!
  for _ in $(seq 1 60); do
    if "$BIN/procwarden" status >/dev/null 2>&1; then
      sleep 0.3
      return 0
    fi
    sleep 0.25
  done
  fail "daemon did not start"
  return 1
}

# Writes ~/.procwarden/config.json (call before start_daemon).
set_config() {
  mkdir -p "$HOME/.procwarden"
  printf '%s\n' "$1" > "$HOME/.procwarden/config.json"
}

stop_daemon() {
  [ -n "$DAEMON_PID" ] || return 0
  kill -TERM "$DAEMON_PID" 2>/dev/null
  wait "$DAEMON_PID" 2>/dev/null
  DAEMON_PID=""
}

# watch_json -> last JSON line of the status stream
watch_json() {
  timeout 3 "$BIN/procwarden" watch --json 2>/dev/null | tail -1
}

# One JSON object with the sessions of the current stream.
session_state() {  # session state by id
  local line id
  line="$(watch_json)"
  [ -n "$line" ] || { echo "unknown"; return; }
  json_get "$line" "[s[\"state\"] for s in d[\"sessions\"] if s[\"id\"]==$1][0]" 2>/dev/null || echo unknown
}

session_members() {
  local line
  line="$(watch_json)"
  [ -n "$line" ] || { echo 0; return; }
  json_get "$line" "[s[\"members\"] for s in d[\"sessions\"] if s[\"id\"]==$1][0]" 2>/dev/null || echo 0
}

active_session_id() {
  local line
  line="$(watch_json)"
  [ -n "$line" ] || return 1
  json_get "$line" 'max(s["id"] for s in d["sessions"])' 2>/dev/null
}

json_field() {  # json_field <python expr over d>
  local line
  line="$(watch_json)"
  [ -n "$line" ] || return 1
  json_get "$line" "$1" 2>/dev/null
}

run_in_session() {  # run_in_session <args...> -> prints "sess <id> pid <pid>"
  "$BIN/procwarden" run --project "$PROJECT" "$@" &
  RUN_PID=$!
}

stop_session() {
  [ -n "$RUN_PID" ] || return 0
  kill -TERM "$RUN_PID" 2>/dev/null
  wait "$RUN_PID" 2>/dev/null
  RUN_PID=""
}

scenario_cleanup() {
  stop_session
  stop_daemon
  [ -n "$WORK" ] && rm -rf "$WORK"
}

scenario_setup() { trap scenario_cleanup EXIT INT TERM; }
