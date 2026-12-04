#!/bin/bash
# Phase 6 / session discovery (watch list): sessions not started with `run`
# are *found* from .procwarden/sessions.json rules and registered only with
# consent (brief Phase 6, DEV-009).
#   * `discover` lists candidates read-only - it never contacts the daemon,
#   * `ctl adopt --id s-… --pid N` is the only way in, labels come from the
#     file, and a pid that does not match its rule is refused,
#   * a process with no matching rule is never listed and never adopted
#     (never adopt silently).
. "$(dirname "$0")/common.sh"
scenario_setup

CAND=""
NOISE=""
cleanup_cand() {
  [ -n "$CAND" ] && kill "$CAND" 2>/dev/null
  [ -n "$NOISE" ] && kill "$NOISE" 2>/dev/null
  wait "$CAND" "$NOISE" 2>/dev/null
  CAND=""
  NOISE=""
}
die() { fail "$1"; cleanup_cand; finish 1; }

"$BIN/procwarden" init --project "$PROJECT" --no-gitignore >/dev/null 2>&1 ||
  die "init failed"

# One rule, keyed by the project working directory.
cat > "$PROJECT/.procwarden/sessions.json" <<JSON
{"version":1,"sessions":[
 {"id":"s-proj","tool":"opencode","project":"my-saas-app","match":{"cwd":"$PROJECT"}}
]}
JSON

# The candidate sits in the project directory and in its own process group
# (setsid), so adopting it registers exactly that one process.
python3 -c 'import os,sys,time; os.chdir(sys.argv[1]); os.setsid(); time.sleep(300)' \
  "$PROJECT" &
CAND=$!
# The noise process shares the uid but not the directory: no rule matches it.
sleep 300 &
NOISE=$!
sleep 1
kill -0 "$CAND" 2>/dev/null || die "candidate process died"

start_daemon || die "daemon did not start"

# --- 1. discover is read-only and lists exactly the candidate ---------------
OUT="$("$BIN/procwarden" discover --project "$PROJECT" 2>&1)"
RC=$?
if [ $RC -eq 0 ] && echo "$OUT" | grep -q "candidate session=s-proj .*pid=$CAND pgid=$CAND "; then
  pass "candidate $CAND listed by discover"
else
  die "discover did not list the candidate (rc=$RC): $OUT"
fi

if echo "$OUT" | grep -q "pid=$NOISE"; then
  die "unmatched process $NOISE was listed as a candidate"
else
  pass "process outside every rule is not listed"
fi

# --- 2. adoption of a pid outside the rule is refused -----------------------
BAD="$("$BIN/procwarden" ctl adopt --id s-proj --pid "$NOISE" --path "$PROJECT" 2>&1)"
RC=$?
if [ $RC -ne 0 ] && echo "$BAD" | grep -qi "does not match"; then
  pass "adopt refused for a pid outside the rule"
else
  die "adopt accepted a pid outside the rule (rc=$RC, $BAD)"
fi

# --- 3. an id that is not in sessions.json cannot be adopted ----------------
GONE="$("$BIN/procwarden" ctl adopt --id s-nope --pid "$CAND" --path "$PROJECT" 2>&1)"
RC=$?
if [ $RC -ne 0 ]; then
  pass "unknown sessions.json id refused ($GONE)"
else
  die "unknown sessions.json id was accepted"
fi

# --- 4. the consent round trip: discover -> adopt, labels from the file ------
ADOPT="$("$BIN/procwarden" ctl adopt --id s-proj --pid "$CAND" --path "$PROJECT" 2>&1)"
RC=$?
SID="$(echo "$ADOPT" | sed -n 's/.*session \([0-9][0-9]*\).*/\1/p')"
if [ $RC -eq 0 ] && [ -n "$SID" ]; then
  pass "adopted session $SID ($ADOPT)"
else
  die "adopt failed (rc=$RC, $ADOPT)"
fi

# --- 5. the adopted session tracks its member -------------------------------
MEMBERS=0
for _ in $(seq 1 20); do
  MEMBERS="$(session_members "$SID")"
  [ "${MEMBERS:-0}" -ge 1 ] 2>/dev/null && break
  sleep 0.5
done
if [ "${MEMBERS:-0}" -ge 1 ] 2>/dev/null; then
  pass "session $SID tracks $MEMBERS member(s)"
else
  die "adopted session $SID has no members"
fi

NAME="$(json_field "[s[\"name\"] for s in d[\"sessions\"] if s[\"id\"]==$SID][0]" 2>/dev/null)"
if [ "$NAME" = "s-proj" ]; then
  pass "sessions.json id reused as Session.name"
else
  die "session name is '$NAME', expected 's-proj'"
fi

# --- 6. the unmatched process stays unmanaged and alive ---------------------
TRACKED="$(json_field "[p[\"sess_id\"] for p in d[\"procs\"] if p[\"pid\"]==$NOISE][0]" 2>/dev/null || echo none)"
if [ "$TRACKED" = "0" ] || [ "$TRACKED" = "none" ]; then
  pass "unmatched process $NOISE never adopted"
else
  die "unmatched process $NOISE landed in session $TRACKED"
fi
kill -0 "$NOISE" 2>/dev/null && pass "unmatched process still alive" ||
  die "unmatched process was signalled"

# --- 7. the same process group is not adopted a second time -----------------
DUP="$("$BIN/procwarden" ctl adopt --id s-proj --pid "$CAND" --path "$PROJECT" 2>&1)"
RC=$?
if [ $RC -ne 0 ]; then
  pass "second adopt of the same group refused ($DUP)"
else
  die "the same process group was adopted twice"
fi

cleanup_cand
[ -n "$FAILED" ] && finish 1
finish 0
