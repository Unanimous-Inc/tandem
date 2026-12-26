#!/bin/sh
# Build tandem-<version>-x86_64.AppImage from the release's Linux tarball.
#
#   APPIMAGETOOL=~/tools/appimagetool-x86_64.AppImage \
#     packaging/appimage/build.sh tandem-4.12.1-linux-x86_64.tar.gz 4.12.1 dist
#
# The AppImage is a directory tree in one file: the compiler in usr/bin, the
# runtime sources it compiles on first use in usr/lib/tandem/runtime, and an
# AppRun that points the compiler at them. A desktop entry and an icon are in
# the image so it appears in a launcher like any other application.
#
# appimagetool needs no FUSE to build, but an AppImage that is not mounted (no
# libfuse, or a container) is run with --appimage-extract-and-run.

set -eu

tarball=${1:-}
version=${2:-}
outdir=${3:-dist}
[ -n "$tarball" ] && [ -n "$version" ] ||
    { printf 'usage: %s <linux-tarball> <version> [outdir]\n' "$0" >&2; exit 2; }
[ -f "$tarball" ] || { printf '%s: no such tarball\n' "$tarball" >&2; exit 1; }

here=$(cd "$(dirname "$0")" && pwd)

tool=${APPIMAGETOOL:-}
if [ -z "$tool" ]; then
    tool=$(command -v appimagetool || true)
fi
[ -n "$tool" ] || {
    printf 'set APPIMAGETOOL to an appimagetool build, from\n  https://github.com/AppImage/appimagetool/releases/tag/continuous\n' >&2
    exit 1
}

tmp=$(mktemp -d "${TMPDIR:-/tmp}/tandem-appimage.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

mkdir "$tmp/tree"
tar -xzf "$tarball" -C "$tmp/tree"
[ -x "$tmp/tree/bin/tandem" ] || { printf '%s holds no bin/tandem\n' "$tarball" >&2; exit 1; }
[ -d "$tmp/tree/runtime" ] || { printf '%s holds no runtime sources\n' "$tarball" >&2; exit 1; }

appdir="$tmp/Tandem.AppDir"
mkdir -p "$appdir/usr/bin" "$appdir/usr/lib/tandem" "$appdir/usr/share/applications" \
    "$appdir/usr/share/icons/hicolor/512x512/apps"

install -m 755 "$tmp/tree/bin/tandem" "$appdir/usr/bin/tandem"
cp -R "$tmp/tree/runtime" "$appdir/usr/lib/tandem/runtime"
if [ -d "$tmp/tree/toolchain" ]; then
    cp -R "$tmp/tree/toolchain" "$appdir/usr/lib/tandem/toolchain"
fi
install -m 755 "$here/AppRun" "$appdir/AppRun"
install -m 644 "$here/tandem.desktop" "$appdir/tandem.desktop"
install -m 644 "$here/tandem.desktop" "$appdir/usr/share/applications/tandem.desktop"

# The icon: the PNG beside this script, so a build needs no SVG renderer. The
# SVG is the source it was rendered from.
if [ -f "$here/tandem.png" ]; then
    icon=$here/tandem.png
elif command -v rsvg-convert >/dev/null 2>&1; then
    rsvg-convert -w 512 -h 512 "$here/tandem.svg" -o "$tmp/tandem.png"
    icon=$tmp/tandem.png
else
    printf 'no tandem.png beside this script and no rsvg-convert to render tandem.svg\n' >&2
    exit 1
fi
install -m 644 "$icon" "$appdir/tandem.png"
install -m 644 "$icon" "$appdir/.DirIcon"
install -m 644 "$icon" "$appdir/usr/share/icons/hicolor/512x512/apps/tandem.png"

mkdir -p "$outdir"
out="$(cd "$outdir" && pwd)/tandem-$version-x86_64.AppImage"
ARCH=x86_64 "$tool" --appimage-extract-and-run --no-appstream "$appdir" "$out" >/dev/null
chmod 755 "$out"

# The image must run and answer with the version it was built from. An AppImage
# is only worth publishing if this line works on the machine that built it.
reported=$("$out" --appimage-extract-and-run --version 2>&1) || {
    printf 'the AppImage did not run: %s\n' "$reported" >&2
    exit 1
}
[ "$reported" = "tandem $version" ] || {
    printf 'the AppImage answered "%s", expected "tandem %s"\n' "$reported" "$version" >&2
    exit 1
}
printf '%s: %s\n' "$out" "$reported"
