#!/bin/sh
# Double-click wrapper for Tandem's install.sh on macOS.
#
# Finder runs a .command file in Terminal. This holds the window open; the
# install itself is install.sh and nothing else. It downloads the release's own
# install.sh -- the same script the repository carries and the site serves at
# /install.sh -- and runs it: uname picks this Mac's archive, SHA256SUMS is
# checked and a mismatch refused, the compiler and its runtime sources land
# beside each other, and the version installed is printed.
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
fi
if [ "$status" -eq 0 ] && ! command -v tandem >/dev/null 2>&1 && [ -x "$HOME/.local/bin/tandem" ]; then
    say "add ~/.local/bin to your PATH to run 'tandem':"
    say "  export PATH=\"\$HOME/.local/bin:\$PATH\""
fi
printf 'Press return to close this window. '
read -r _ || true
exit "$status"
