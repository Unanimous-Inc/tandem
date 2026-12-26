#!/bin/sh
# Build tandem_<version>_amd64.deb from the release's Linux tarball.
#
#   packaging/deb/build.sh tandem-4.12.1-linux-x86_64.tar.gz 4.12.1 dist
#
# The package puts the compiler in /usr/lib/tandem/bin with the runtime sources
# beside it in /usr/lib/tandem/runtime and the bundled clang, lld and LLVM
# libraries in /usr/lib/tandem/toolchain, and /usr/bin/tandem is a symlink to
# the binary. There are no maintainer scripts: nothing runs at install time and
# nothing is left behind by dpkg -r.

set -eu

tarball=${1:-}
version=${2:-}
outdir=${3:-dist}
[ -n "$tarball" ] && [ -n "$version" ] ||
    { printf 'usage: %s <linux-tarball> <version> [outdir]\n' "$0" >&2; exit 2; }
[ -f "$tarball" ] || { printf '%s: no such tarball\n' "$tarball" >&2; exit 1; }
command -v dpkg-deb >/dev/null 2>&1 || { printf 'dpkg-deb is not installed\n' >&2; exit 1; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/tandem-deb.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

mkdir "$tmp/tree"
tar -xzf "$tarball" -C "$tmp/tree"
[ -x "$tmp/tree/bin/tandem" ] || { printf '%s holds no bin/tandem\n' "$tarball" >&2; exit 1; }
[ -d "$tmp/tree/runtime" ] || { printf '%s holds no runtime sources\n' "$tarball" >&2; exit 1; }

root="$tmp/pkg"
mkdir -p "$root/DEBIAN" "$root/usr/bin" "$root/usr/lib/tandem/bin" "$root/usr/share/doc/tandem"
install -m 755 "$tmp/tree/bin/tandem" "$root/usr/lib/tandem/bin/tandem"
cp -R "$tmp/tree/runtime" "$root/usr/lib/tandem/runtime"
chmod -R u=rwX,go=rX "$root/usr/lib/tandem/runtime"
if [ -d "$tmp/tree/toolchain" ]; then
    cp -R "$tmp/tree/toolchain" "$root/usr/lib/tandem/toolchain"
    chmod -R u=rwX,go=rX "$root/usr/lib/tandem/toolchain"
fi
ln -s ../lib/tandem/bin/tandem "$root/usr/bin/tandem"

# The licence line the repository carries, in the place a Debian package keeps it.
repo=$(cd "$(dirname "$0")/../.." && pwd)
[ -f "$repo/LICENSE" ] && install -m 644 "$repo/LICENSE" "$root/usr/share/doc/tandem/copyright"

size=$(du -sk --exclude=DEBIAN "$root" | cut -f1)
cat >"$root/DEBIAN/control" <<CONTROL
Package: tandem
Version: $version
Section: devel
Priority: optional
Architecture: amd64
Installed-Size: $size
Depends: gcc
Recommends: libssl3 | libssl1.1
Maintainer: Shahzain Khan <98838596+ArtificialXDev@users.noreply.github.com>
Homepage: https://github.com/Unanimous-Inc/tandem
Description: A small TypeScript-flavoured language that compiles to native code
 Tandem compiles .tdm sources to a native binary through LLVM. The compiler and
 its runtime are written in C; the compiler emits LLVM IR and clang turns it into
 an executable.
 .
 The package carries its own clang, ld.lld and LLVM libraries in
 /usr/lib/tandem/toolchain and links every program through that ld.lld. The
 runtime sources are installed in /usr/lib/tandem/runtime and compiled on first
 use; the C library's development files provide the headers and startup objects
 they need.
CONTROL

mkdir -p "$outdir"
out="$(cd "$outdir" && pwd)/tandem_${version}_amd64.deb"
dpkg-deb --root-owner-group -Zxz --build "$root" "$out" >/dev/null
printf '%s\n' "$out"
