#!/bin/sh
# Double-click installer for Tandem on macOS.
#
# Finder runs a .command file in Terminal. This fetches the release's install.sh
# and runs it: that script reads uname, picks the archive for this Mac, checks it
# against the release's SHA256SUMS, refuses a mismatch, installs the compiler and
# its runtime sources, and prints the version it installed.
#
# Gatekeeper has not seen this file before, so the first open is right-click ->
# Open -> Open. After that a double-click works.

set -u

say() { printf '%s\n' "$*"; }

url="https://github.com/Unanimous-Inc/tandem/releases/latest/download/install.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/tandem-install.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

say "downloading the Tandem installer from $url"
if ! curl -fsSL --connect-timeout 20 --retry 2 "$url" -o "$tmp/install.sh"; then
    say "cannot download the installer; nothing was changed"
    printf 'Press return to close this window. '
    read -r _ || true
    exit 1
fi

sh "$tmp/install.sh" "$@"
status=$?

say ""
if [ "$status" -ne 0 ]; then
    say "the installer stopped with exit $status; nothing was installed by it"
elif command -v tandem >/dev/null 2>&1; then
    say "done: $(tandem --version)"
    say "try: tandem run hello.tdm"
elif [ -x "$HOME/.local/bin/tandem" ]; then
    say "done: $("$HOME/.local/bin/tandem" --version)"
    say "$HOME/.local/bin is not on your PATH; add this to ~/.zshrc:"
    say "  export PATH=\"\$HOME/.local/bin:\$PATH\""
    say "then open a new Terminal and run: tandem --version"
else
    say "done: $(/usr/local/bin/tandem --version)"
fi
printf 'Press return to close this window. '
read -r _ || true
exit "$status"
