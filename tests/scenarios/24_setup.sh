#!/bin/bash
# First-run setup (every session vs specific agents) + graphify auto-install.
#
#   procwarden setup --mode every|specific   - auto-wrap vs agent instructions
#   procwarden install                       - auto-installs/updates graphify
. "$(dirname "$0")/common.sh"
scenario_setup

# --------------------------------------------------------- setup --show ----
OUT="$("$BIN/procwarden" setup --show 2>&1)"
echo "$OUT" | grep -q "not configured" && pass "setup --show before config" ||
    fail "setup --show before config: $OUT"

# ------------------------------------- setup without --mode (non-interactive) --
OUT="$("$BIN/procwarden" setup </dev/null 2>&1)"
RC=$?
[ $RC -eq 2 ] && pass "setup without --mode exits 2 (non-tty)" ||
    fail "setup without --mode: rc=$RC out=$OUT"

# ------------------------------------------------------- specific agents ----
cd "$PROJECT" || finish 1
OUT="$("$BIN/procwarden" setup --mode specific --agents claude,codex 2>&1)"
echo "$OUT" | grep -q "procwarden run --" && pass "snippet says to use procwarden run" ||
    fail "snippet missing: $OUT"
echo "$OUT" | grep -qi "windows" && pass "snippet carries the Windows/WSL note" ||
    fail "no Windows note: $OUT"
echo "$OUT" | grep -qi "claude" && echo "$OUT" | grep -qi "codex" &&
    pass "snippet covers both claude and codex" || fail "agents missing: $OUT"

# --write puts the snippet into the project config files, idempotently.
"$BIN/procwarden" setup --mode specific --agents claude,codex --write >/dev/null 2>&1
[ -f "$PROJECT/CLAUDE.md" ] && pass "wrote CLAUDE.md" || fail "no CLAUDE.md"
[ -f "$PROJECT/AGENTS.md" ] && pass "wrote AGENTS.md" || fail "no AGENTS.md"
grep -q "ProcWarden (memory warden)" "$PROJECT/CLAUDE.md" && pass "CLAUDE.md has the block" ||
    fail "CLAUDE.md content"
N1=$(wc -l < "$PROJECT/CLAUDE.md")
"$BIN/procwarden" setup --mode specific --agents claude,codex --write >/dev/null 2>&1
N2=$(wc -l < "$PROJECT/CLAUDE.md")
[ "$N1" = "$N2" ] && pass "specific --write is idempotent" ||
    fail "CLAUDE.md grew on re-run ($N1 -> $N2)"

# ------------------------------------------------------------ every session --
"$BIN/procwarden" setup --mode every --agents claude,codex >/dev/null 2>&1
[ -f "$HOME/.procwarden/wrap.sh" ] && pass "wrote wrap.sh" || fail "no wrap.sh"
grep -q "exec procwarden run --" "$HOME/.procwarden/wrap.sh" &&
    pass "wrap.sh wraps through procwarden run" || fail "wrap.sh content"
grep -q "claude()" "$HOME/.procwarden/wrap.sh" && pass "wrap.sh defines claude()" || fail "no claude()"
grep -q "codex()" "$HOME/.procwarden/wrap.sh" && pass "wrap.sh defines codex()" || fail "no codex()"
grep -q "\.procwarden/wrap.sh" "$HOME/.zshrc" && pass "zshrc sources wrap.sh" || fail "zshrc not sourced"
grep -q "\.procwarden/wrap.sh" "$HOME/.bashrc" && pass "bashrc sources wrap.sh" || fail "bashrc not sourced"

Z1=$(grep -c "procwarden/wrap.sh" "$HOME/.zshrc")
"$BIN/procwarden" setup --mode every --agents claude,codex >/dev/null 2>&1
Z2=$(grep -c "procwarden/wrap.sh" "$HOME/.zshrc")
[ "$Z1" = "$Z2" ] && pass "every is idempotent (no duplicate source line)" ||
    fail "zshrc gained a duplicate ($Z1 -> $Z2)"

grep -q '"every"' "$HOME/.procwarden/setup.json" && grep -q '"claude"' "$HOME/.procwarden/setup.json" &&
    pass "setup.json records mode=every" || fail "setup.json missing the choice"

# --------------------------------------------------- graphify auto-install --
mkdir -p "$WORK/fakepy" "$WORK/fakebin"
cat > "$WORK/fakepy/python3" <<PYEOF
#!/bin/bash
echo "\$@" >> "$WORK/pip.log"
exit 0
PYEOF
chmod +x "$WORK/fakepy/python3"
cat > "$WORK/fakebin/graphify" <<'GE'
#!/bin/bash
exit 0
GE
chmod +x "$WORK/fakebin/graphify"

# Case A: graphify missing -> the default tries `pip install graphify` (not
# --upgrade), then falls back to the refusal because the fake pip installs
# nothing. A minimal PATH keeps the real graphify (if any) out of the search.
rm -f "$WORK/pip.log"
OUT="$(PATH="$WORK/fakepy" "$BIN/procwarden" install --no-start --no-init --no-setup 2>&1)"
RC=$?
if grep -q "install graphify" "$WORK/pip.log" && ! grep -q -- "--upgrade" "$WORK/pip.log"; then
    pass "missing graphify -> pip install (not --upgrade)"
else
    fail "pip log: $(cat "$WORK/pip.log")"
fi
[ $RC -ne 0 ] && echo "$OUT" | grep -qi "graphify must be installed first" &&
    pass "auto-install falls back to the refusal when pip cannot install" ||
    fail "no refusal: rc=$RC out=$OUT"

# Case B: graphify present -> the default runs `pip install --upgrade`, then
# proceeds (the fake graphify satisfies the gate).
rm -f "$WORK/pip.log"
OUT="$(PATH="$WORK/fakepy:$WORK/fakebin" "$BIN/procwarden" install --no-start --no-init --no-setup 2>&1)"
RC=$?
if grep -q -- "--upgrade" "$WORK/pip.log" && grep -q "install" "$WORK/pip.log" &&
   grep -q "graphify" "$WORK/pip.log"; then
    pass "present graphify -> pip install --upgrade"
else
    fail "pip log: $(cat "$WORK/pip.log")"
fi
[ $RC -eq 0 ] && [ -f "$HOME/.procwarden/install.json" ] && pass "install proceeds after the update" ||
    fail "install after update: rc=$RC out=$OUT"

[ -n "$FAILED" ] && finish 1
finish 0
