#!/bin/bash
# Homebrew install smoke. Opt-in on purpose: a real `brew install` is slow,
# needs the network and a working Xcode/CLT, and writes to the real Homebrew, so
# it runs only when PW_TEST_BREW_INSTALL=1. The default skips, keeping the suite
# network-free and non-invasive.
#
#   PW_TEST_BREW_INSTALL=1 bash tests/scenarios/26_brew_install.sh
. "$(dirname "$0")/common.sh"
scenario_setup

command -v brew >/dev/null 2>&1 || { skip "brew not installed"; finish 0; }
[ "${PW_TEST_BREW_INSTALL:-}" = "1" ] ||
    { skip "set PW_TEST_BREW_INSTALL=1 to run the real brew install"; finish 0; }

# Tap + trust (idempotent; trust is a no-op on older Homebrew).
brew tap Aliixxx0/procwarden >/dev/null 2>&1
brew trust Aliixxx0/procwarden >/dev/null 2>&1 || true

INFO="$(brew info Aliixxx0/procwarden/procwarden 2>&1)"
echo "$INFO" | grep -q "0.2.0" && pass "formula resolves at 0.2.0" ||
    fail "formula does not resolve 0.2.0: $INFO"

# The real install, bounded (a source build clones + compiles, hence 600 s).
if with_timeout 600 brew install Aliixxx0/procwarden/procwarden > "$WORK/brew-install.log" 2>&1; then
    pass "brew install procwarden succeeded"
else
    fail "brew install failed: $(tail -15 "$WORK/brew-install.log")"
    finish 1
fi

"$(brew --prefix)/bin/procwarden" --version | grep -q "0.2.0" &&
    pass "installed procwarden reports 0.2.0" || fail "installed binary version mismatch"

brew uninstall Aliixxx0/procwarden/procwarden >/dev/null 2>&1
pass "uninstalled (cleanup)"

[ -n "$FAILED" ] && finish 1
finish 0
