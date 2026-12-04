#!/bin/bash
# Phase 11: disk reporting (measured directory-size change) and the stray
# Biome cleanup item.
#
# Everything is synthetic: a cache directory inside the throw-away $HOME,
# configured through this scenario's cleanup-rules.json, and a compiled
# process named "biome" whose argv carries __run_server. The machine's real
# biome processes and ~/Library/Caches/dev.biomejs.biome are never signalled
# or deleted: the RAM plan is approved only when the stray pid list holds
# exactly our synthetic process.
. "$(dirname "$0")/common.sh"

# This scenario owns a synthetic process, so `finish` must reap it on every
# exit path (INT/TERM included). Overridden here rather than in common.sh:
# no EXIT trap is allowed there (see the comment in common.sh).
STRAY_PID=""
finish() {
  local rc=${1:-0}
  if [ -n "$STRAY_PID" ]; then
    kill -KILL "$STRAY_PID" 2>/dev/null
    STRAY_PID=""
  fi
  scenario_cleanup
  trap - INT TERM
  exit "$rc"
}
scenario_setup

# wait_gone <pid> <seconds>: poll until the pid is dead.
wait_gone() {
  local i=0
  while kill -0 "$1" 2>/dev/null; do
    i=$((i + 1))
    [ "$i" -ge $(($2 * 4)) ] && return 1
    sleep 0.25
  done
  return 0
}

# wait_log <pattern> <seconds>: poll until the daemon log holds the pattern.
wait_log() {
  local i=0
  while ! grep -q "$1" "$LOG" 2>/dev/null; do
    i=$((i + 1))
    [ "$i" -ge $(($2 * 4)) ] && return 1
    sleep 0.25
  done
  return 0
}

set_config '{"cleanup":{"include":["biome"]}}'
start_daemon || finish 1

# Synthetic stray process: basename exactly "biome", argv marker
# __run_server. A copied macOS platform binary would be SIGKILLed at exec
# (codesign verifies, exec dies: 9), and a script reports the interpreter's
# name - so compile a three-line sleeper instead.
mkdir -p "$WORK/bin"
cat > "$WORK/stray.c" <<'C'
#include <unistd.h>
int main(void) { for (;;) { (void)sleep(60); } }
C
cc -o "$WORK/bin/biome" "$WORK/stray.c" 2>/dev/null || { fail "cc unavailable"; finish 1; }
"$WORK/bin/biome" __run_server >/dev/null 2>&1 &
STRAY_PID=$!
sleep 1
kill -0 "$STRAY_PID" 2>/dev/null || { fail "synthetic stray did not start"; finish 1; }
pass "synthetic stray biome process running (pid $STRAY_PID)"

# (a) Without cleanup-rules.json there is no machine-verified cleanup
# manifest, so no process item may even be planned.
PLAN="$("$BIN/procwarden" cleanup plan --ram-only 2>&1)" || { fail "plan failed: $PLAN"; finish 1; }
case "$PLAN" in
  *"stray Biome"*) fail "stray item planned without cleanup-rules.json: $PLAN"; finish 1 ;;
  *) pass "no stray item without cleanup-rules.json" ;;
esac

# Synthetic cache, configured through cleanup-rules.json (the override
# source). It replaces the built-in candidates entirely, so no real cache
# path can be planned here.
CACHE="$HOME/Library/Caches/dev.biomejs.scenario"
mkdir -p "$CACHE"
dd if=/dev/zero of="$CACHE/blob" bs=1048576 count=64 2>/dev/null
mkdir -p "$HOME/.procwarden"
cat > "$HOME/.procwarden/cleanup-rules.json" <<'JSON'
{"caches":[{"label":"biome","path":"~/Library/Caches/dev.biomejs.scenario","command":""}]}
JSON

# (b) With the manifest present the stray becomes a plan item stating the
# pid list and cwd.
PLAN="$("$BIN/procwarden" cleanup plan --ram-only 2>&1)" || { fail "plan failed: $PLAN"; finish 1; }
case "$PLAN" in
  *"stray Biome server/LSP processes"*) pass "stray Biome item planned" ;;
  *) fail "no stray item in plan: $PLAN"; finish 1 ;;
esac
STRAY_LINE="$(echo "$PLAN" | grep 'stray Biome')"
echo "$STRAY_LINE" | grep -q "$STRAY_PID" && pass "plan lists the stray pid" ||
  { fail "stray pid missing from plan: $STRAY_LINE"; finish 1; }
echo "$STRAY_LINE" | grep -q "cwd " && pass "plan states the cwd" ||
  fail "no cwd in stray detail: $STRAY_LINE"

# (c) Approve the RAM plan only when our pid is the whole list - the
# machine's real biome processes must never be signalled by this scenario.
LISTED="$(echo "$STRAY_LINE" | sed -n 's/.*pids \([0-9,]*\) cwd.*/\1/p')"
if [ "$LISTED" = "$STRAY_PID" ]; then
  HASH="$(echo "$PLAN" | awk '/approve with/{print $NF}')"
  [ -n "$HASH" ] || { fail "no hash in plan output"; finish 1; }
  OUT="$("$BIN/procwarden" cleanup approve "$HASH" 2>&1)"
  [ $? -eq 0 ] && pass "RAM plan approved ($HASH)" || fail "approve rejected: $OUT"
  if wait_gone "$STRAY_PID" 15; then
    STRAY_PID=""
    pass "stray process stopped by the approved plan"
  else
    fail "stray process still alive after approval"
  fi
  wait_log "estimate" 15 && pass "RAM freed estimate reported" ||
    fail "no RAM freed estimate in the log"
else
  skip "real biome processes present in the plan ($LISTED); RAM plan not approved"
fi

# (d) Disk item: the synthetic cache, reported as a measured size change.
DPLAN="$("$BIN/procwarden" cleanup plan --disk-only 2>&1)" || { fail "disk plan failed: $DPLAN"; finish 1; }
case "$DPLAN" in
  *"biome cache"*) pass "biome cache item planned" ;;
  *) fail "no biome cache item: $DPLAN"; finish 1 ;;
esac
# The status table truncates detail at 95 chars, so match a prefix that
# always fits; the full path is still what the executor deletes.
CACHE_PREFIX="$(printf '%.90s' "$CACHE")"
echo "$DPLAN" | grep -qF "$CACHE_PREFIX" && pass "cache item names the synthetic path" ||
  fail "cache path missing from plan: $DPLAN"
HASH="$(echo "$DPLAN" | awk '/approve with/{print $NF}')"
[ -n "$HASH" ] || { fail "no hash in disk plan"; finish 1; }
OUT="$("$BIN/procwarden" cleanup approve "$HASH" 2>&1)"
[ $? -eq 0 ] && pass "disk plan approved ($HASH)" || fail "disk approve rejected: $OUT"

i=0
while [ -e "$CACHE" ] && [ "$i" -lt 60 ]; do
  i=$((i + 1))
  sleep 0.25
done
[ ! -e "$CACHE" ] && pass "synthetic cache directory removed" ||
  fail "cache directory still present: $CACHE"

wait_log "GB disk freed" 15 && pass "disk freed reported in the log" ||
  fail "no disk freed report in the log"

[ -n "$FAILED" ] && finish 1
finish 0
