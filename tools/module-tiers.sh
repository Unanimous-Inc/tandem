#!/usr/bin/env bash
# The tier every lib/ and std/ module declares, rendered as the Markdown table
# docs/no-std.md carries. The first line of each module is its declaration:
# `#![no_std]` or `#![tier = "core|alloc|std"]`.
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 2
printf '| module | tier |\n| --- | --- |\n'
bad=0
while IFS= read -r f; do
    first=$(head -n 1 "$f")
    case "$first" in
        '#![no_std]'|'#![tier = "core"]') tier=core ;;
        '#![tier = "alloc"]') tier=alloc ;;
        '#![tier = "std"]') tier=std ;;
        *)
            echo "tools/module-tiers.sh: $f has no tier declaration on its first line" >&2
            bad=1
            continue
            ;;
    esac
    printf '| %s | %s |\n' "$f" "$tier"
done < <(find lib std -name '*.tdm' -print | LC_ALL=C sort)
exit "$bad"
