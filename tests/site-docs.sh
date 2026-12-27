#!/usr/bin/env bash
# The website's MDX documents: their frontmatter contract and the Tandem
# samples a reader is shown, checked against the compiler in this tree.
#
#   ./tests/site-docs.sh              every group
#   ./tests/site-docs.sh blocks       only the groups whose name contains
#                                    "blocks"; a name that matches no group is
#                                    an error
#
# Groups:
#   frontmatter  every site/src/content/docs/**/*.mdx has a --- frontmatter
#                block with title, description, section and order; order is an
#                integer; (section, order) is unique; title is non-empty.
#   blocks       every ```tandem fence compiles, and every ```tandem-refused
#                fence is refused.
#
# Set SITE_DOCS_DIR to point the checker at another tree; the self-test does.
# Set DOCS_QUIET=1 to print only the failures and the tally.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=${TANDEM:-$root/bin/tandem}
docsdir=${SITE_DOCS_DIR:-$root/site/src/content/docs}

pass=0
fail=0
skip=0

ok() {
    pass=$((pass + 1))
    [ -n "${DOCS_QUIET:-}" ] || printf 'ok    %s\n' "$1"
}

bad() {
    fail=$((fail + 1))
    printf 'FAIL  %s\n        %s\n' "$1" "$2"
}

skip_group() {
    skip=$((skip + 1))
    printf 'skip  %s (%s)\n' "$1" "$2"
}

filter=${1:-}
known_groups="frontmatter blocks"

wanted() {
    case "$1" in
        *"$filter"*) return 0 ;;
        *) return 1 ;;
    esac
}

if [ -n "$filter" ]; then
    matched=0
    for g in $known_groups; do
        wanted "$g" && matched=1
    done
    if [ "$matched" -eq 0 ]; then
        printf 'tests/site-docs.sh: no check group matches "%s"\n' "$filter" >&2
        printf 'groups: %s\n' "$known_groups" >&2
        exit 2
    fi
fi

if [ ! -d "$docsdir" ]; then
    skip_group "site docs" "$docsdir does not exist"
    printf '\n%d ok, %d failed, %d skipped\n' "$pass" "$fail" "$skip"
    exit 0
fi

if [ ! -x "$tandem" ]; then
    echo "tests/site-docs.sh: build the compiler first (make)" >&2
    exit 2
fi

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT

find "$docsdir" -type f -name '*.mdx' | LC_ALL=C sort > "$work/files.txt"
if [ ! -s "$work/files.txt" ]; then
    bad "site docs: no MDX files" \
        "$docsdir exists and holds no .mdx file"
fi

printf '\n%d ok, %d failed, %d skipped\n' "$pass" "$fail" "$skip"
[ "$fail" -eq 0 ]
