#!/bin/sh
# Install Tandem from a GitHub release. One script for every machine a release
# carries: Linux x86-64, macOS Apple silicon and macOS Intel.
#
#   curl -fsSL https://tandem.artificialx.dev/install.sh | sh
#   ./install.sh --version 4.12.0     # a release other than the latest
#   ./install.sh --prefix "$HOME/opt" # somewhere other than /usr/local or ~/.local
#   ./install.sh --dry-run            # say what would happen, write nothing
#
# This file is the one installer: the site's /install.sh serves these same bytes,
# every GitHub release attaches this same file, and install-macos.command (the
# double-click wrapper for a Mac) downloads and runs it without any install
# logic of its own.
#
# The archive is checked against the release's own SHA256SUMS and refused when
# the hash does not match, so a proxy that hands back a different file does not
# get a compiler installed from it.
#
# An installed tree is `lib/tandem/tandem` (the compiler) beside
# `lib/tandem/runtime` (the runtime sources it compiles on first use) and
# `lib/tandem/toolchain` (the clang and lld the archive carries), with a
# launcher in `bin/tandem`. The launcher sets TANDEM_RUNTIME because the
# compiler looks for its runtime beside the binary it was started from, and a
# symlink in bin/ does not resolve to lib/ on every platform.

set -eu

repo=Unanimous-Inc/tandem
version=""
prefix=""
dry_run=0

die() {
    printf 'tandem-install: %s\n' "$*" >&2
    exit 1
}

say() {
    printf '%s\n' "$*"
}

usage() {
    cat <<'EOF'
Usage: install.sh [options]

Installs the Tandem compiler for this machine from its GitHub release.

Options
  --version <v>   the release to install, like --version 4.12.0 (default: latest)
  --prefix <dir>  an absolute directory to install under (default: /usr/local when
                  it is writable, else ~/.local); the launcher goes in <dir>/bin
  --dry-run       print the version, the archive and the destination, write nothing
  -h, --help      show this message

Supported: Linux x86-64, macOS on Apple silicon and macOS on Intel. This one
script reads uname and picks the archive for the machine; there is no build for
anything else, and it says so rather than guessing.

The Linux archive carries its own toolchain: clang, ld.lld and the LLVM
libraries they load, installed beside the compiler. Compiling a program still
needs the C library's development files (headers and startup objects). The
macOS archives use the Xcode command-line tools' clang.
EOF
}

while [ $# -gt 0 ]; do
    case $1 in
        --version)
            [ $# -ge 2 ] || die "--version needs a release name, like --version 4.12.0"
            version=$2
            shift 2
            ;;
        --version=*)
            version=${1#*=}
            shift
            ;;
        --prefix)
            [ $# -ge 2 ] || die "--prefix needs a directory"
            prefix=$2
            shift 2
            ;;
        --prefix=*)
            prefix=${1#*=}
            shift
            ;;
        --dry-run)
            dry_run=1
            shift
            ;;
        -h | --help)
            usage
            exit 0
            ;;
        *)
            die "unknown argument '$1' (see --help)"
            ;;
    esac
done

[ -n "${HOME:-}" ] || die "HOME is not set; run this as the user who will use the compiler"

# --- the machine this is ----------------------------------------------------
os=$(uname -s)
arch=$(uname -m)
case "$os/$arch" in
    Linux/x86_64 | Linux/amd64) target=linux-x86_64 ;;
    Darwin/arm64 | Darwin/aarch64) target=macos-arm64 ;;
    Darwin/x86_64) target=macos-x86_64 ;;
    *)
        die "there is no Tandem build for $os $arch: the releases carry Linux x86-64, macOS Apple silicon and macOS Intel builds, and nothing else."
        ;;
esac

# --- fetching ---------------------------------------------------------------
have_curl=0
command -v curl >/dev/null 2>&1 && have_curl=1
if [ "$have_curl" -eq 0 ]; then
    command -v wget >/dev/null 2>&1 || die "this needs curl or wget to download the release"
fi

site=https://github.com/$repo

# fetch URL: print the response body on stdout.
fetch() {
    if [ "$have_curl" -eq 1 ]; then
        curl -fsSL --connect-timeout 20 --retry 2 --retry-delay 1 "$1"
    else
        wget -qO- --tries=2 --timeout=20 "$1"
    fi
}

# The tag of the latest release, without the leading v. The redirect on
# /releases/latest names it and costs no API quota, so it is tried first.
latest_version() {
    resolved=""
    if [ "$have_curl" -eq 1 ]; then
        resolved=$(curl -fsSIL -o /dev/null -w '%{url_effective}' "$site/releases/latest" 2>/dev/null || true)
        case "$resolved" in
            */tag/v*) printf '%s\n' "${resolved##*/tag/v}" && return 0 ;;
        esac
    fi
    fetch "https://api.github.com/repos/$repo/releases/latest" |
        sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"v\{0,1\}\([^"]\{1,\}\)".*/\1/p' |
        head -n 1
}

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | cut -d' ' -f1
    elif command -v openssl >/dev/null 2>&1; then
        openssl dgst -sha256 "$1" | sed 's/.*[= ]\([0-9a-f]\{64\}\)$/\1/'
    elif command -v sha256 >/dev/null 2>&1; then
        sha256 -q "$1"
    else
        die "no sha256 tool here (sha256sum, shasum, openssl or sha256); cannot verify the archive, so nothing is installed"
    fi
}

if [ -z "$version" ]; then
    version=$(latest_version) || die "cannot ask GitHub for the latest release; name one with --version <v>"
fi
version=${version#v}
case "$version" in
    [0-9]*.[0-9]*.[0-9]*) ;;
    *) die "could not work out which release to install ('$version'); name one with --version <v>" ;;
esac

asset="tandem-$version-$target.tar.gz"
base="$site/releases/download/v$version"

# --- where it goes ----------------------------------------------------------
if [ -z "$prefix" ]; then
    if [ -w /usr/local/bin ] 2>/dev/null && [ -w /usr/local/lib ] 2>/dev/null; then
        prefix=/usr/local
    else
        prefix=$HOME/.local
    fi
fi
case "$prefix" in
    /?*) ;;
    *) die "--prefix needs an absolute path, not '$prefix'" ;;
esac
lib=$prefix/lib/tandem

if [ "$dry_run" -eq 1 ]; then
    say "tandem $version for $os $arch"
    say "  archive:     $base/$asset"
    say "  checksums:   $base/SHA256SUMS"
    say "  compiler:    $lib/tandem"
    say "  runtime:     $lib/runtime"
    say "  toolchain:   $lib/toolchain (when the archive carries one)"
    say "  launcher:    $prefix/bin/tandem"
    say "dry run: nothing downloaded, nothing written"
    exit 0
fi

# --- download and verify ----------------------------------------------------
tmp=$(mktemp -d "${TMPDIR:-/tmp}/tandem-install.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM

say "downloading $asset"
fetch "$base/$asset" >"$tmp/$asset" || die "cannot download $base/$asset"
fetch "$base/SHA256SUMS" >"$tmp/SHA256SUMS" || die "cannot download $base/SHA256SUMS; a release with no checksums is not installed from here"

want=$(awk -v name="$asset" '
    { n = $2; sub(/^\*/, "", n); sub(/^\.\//, "", n); if (n == name) { print $1; exit } }
' "$tmp/SHA256SUMS")
[ -n "$want" ] || die "SHA256SUMS has no line for $asset; refusing to install an archive nothing vouches for"
got=$(sha256_of "$tmp/$asset")
[ "$want" = "$got" ] || die "refusing to install $asset: it hashes to $got and SHA256SUMS says $want"

say "verified against SHA256SUMS ($got)"

mkdir "$tmp/unpack"
tar -xzf "$tmp/$asset" -C "$tmp/unpack" || die "cannot unpack $asset"
if [ -x "$tmp/unpack/bin/tandem" ]; then
    binary=$tmp/unpack/bin/tandem
else
    binary=$tmp/unpack/tandem
fi
[ -x "$binary" ] || die "the archive holds no tandem binary at bin/tandem or tandem"
[ -d "$tmp/unpack/runtime" ] || die "the archive holds no runtime sources; the compiler compiles them on first use and cannot run without them"

# --- install ----------------------------------------------------------------
rm -rf "$lib"
mkdir -p "$lib" "$prefix/bin"
cp -R "$tmp/unpack/runtime" "$lib/runtime"
if [ -d "$tmp/unpack/toolchain" ]; then
    cp -R "$tmp/unpack/toolchain" "$lib/toolchain"
fi
cp "$binary" "$lib/tandem"
chmod 755 "$lib/tandem"

# The launcher is a script rather than a symlink: the compiler finds its runtime
# beside the binary or in TANDEM_RUNTIME, and a symlink in bin/ resolves to
# itself on macOS, where the lookup would then find nothing.
cat >"$prefix/bin/tandem" <<LAUNCHER
#!/bin/sh
# Installed by Tandem's install.sh. The compiler is in lib/tandem beside the
# runtime sources it compiles on first use.
TANDEM_RUNTIME="$lib/runtime"
export TANDEM_RUNTIME
exec "$lib/tandem" "\$@"
LAUNCHER
chmod 755 "$prefix/bin/tandem"

installed=$("$prefix/bin/tandem" --version 2>&1) ||
    die "installed to $lib but '$prefix/bin/tandem --version' failed: $installed"

say "$installed installed: $prefix/bin/tandem"

case ":${PATH:-}:" in
    *":$prefix/bin:"*) ;;
    *) say "note: $prefix/bin is not on your PATH; add it to your shell profile to run 'tandem'" ;;
esac

if [ ! -x "$lib/toolchain/bin/clang" ]; then
    command -v clang >/dev/null 2>&1 ||
        say "note: clang is not on your PATH. 'tandem --version' works without it, compiling a program does not"
fi
