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

# ---- frontmatter ----------------------------------------------------------

# The frontmatter block of a file as "<kind>\t<line>\t<key>\t<value>" records:
#   field    a key: value line
#   syntax   a non-blank line with no colon
#   noopen   line 1 is not ---
#   noclose  the closing --- is missing
frontmatter_records() {
    awk -v file="$2" '
        function trim(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s }
        function bare(s) {
            if (s ~ /^".*"$/ || s ~ /^\x27.*\x27$/) return substr(s, 2, length(s) - 2)
            return s
        }
        NR == 1 {
            if ($0 ~ /^---[ \t]*$/) { inside = 1; next }
            printf "noopen\t1\t\t\n"
            exit
        }
        inside && /^---[ \t]*$/ { closed = 1; exit }
        inside {
            line = $0
            sub(/\r$/, "", line)
            if (line ~ /^[ \t]*$/ || line ~ /^[ \t]*#/) next
            colon = index(line, ":")
            if (colon == 0) {
                printf "syntax\t%d\t\t%s\n", NR, line
                next
            }
            key = trim(substr(line, 1, colon - 1))
            val = bare(trim(substr(line, colon + 1)))
            printf "field\t%d\t%s\t%s\n", NR, key, val
        }
        END { if (inside && !closed) printf "noclose\t1\t\t\n" }
    ' "$1"
}

check_frontmatter() {
    name=frontmatter
    wanted "$name" || return

    files=0
    : > "$work/orders.tsv"
    while IFS= read -r f; do
        [ -n "$f" ] || continue
        files=$((files + 1))
        rel=${f#"$docsdir"/}
        frontmatter_records "$f" "$rel" > "$work/fm.txt"

        has_title=0; has_description=0; has_section=0; has_order=0
        file_bad=0
        while IFS=$'\t' read -r kind line key val; do
            case "$kind" in
                noopen)
                    bad "$name: $rel:1 has no frontmatter" \
                        "the file must open with a --- block carrying title, description, section and order"
                    file_bad=1
                    ;;
                noclose)
                    bad "$name: $rel:1 frontmatter is never closed" \
                        "the --- block that opens on line 1 has no closing ---"
                    file_bad=1
                    ;;
                syntax)
                    bad "$name: $rel:$line is not a key: value pair" \
                        "frontmatter line: ${val:0:72}"
                    file_bad=1
                    ;;
                field)
                    case "$key" in
                        title) has_title=1; title_line=$line; title_val=$val ;;
                        description) has_description=1; description_line=$line; description_val=$val ;;
                        section) has_section=1; section_line=$line; section_val=$val ;;
                        order) has_order=1; order_line=$line; order_val=$val ;;
                    esac
                    ;;
            esac
        done < "$work/fm.txt"

        if [ "$file_bad" -eq 0 ]; then
            for key in title description section order; do
                case "$key" in
                    title) present=$has_title ;;
                    description) present=$has_description ;;
                    section) present=$has_section ;;
                    order) present=$has_order ;;
                esac
                if [ "$present" -eq 0 ]; then
                    bad "$name: $rel has no $key" \
                        "frontmatter must carry title, description, section and order"
                    file_bad=1
                fi
            done
        fi

        if [ "$file_bad" -eq 0 ]; then
            [ -z "$title_val" ] && {
                bad "$name: $rel:$title_line title is empty" \
                    "title must be a non-empty string"
                file_bad=1
            }
            [ -z "$description_val" ] && {
                bad "$name: $rel:$description_line description is empty" \
                    "description must be a non-empty string"
                file_bad=1
            }
            [ -z "$section_val" ] && {
                bad "$name: $rel:$section_line section is empty" \
                    "section must be a non-empty string"
                file_bad=1
            }
        fi

        if [ "$file_bad" -eq 0 ]; then
            if ! printf '%s' "$order_val" | grep -Eq '^-?[0-9]+$'; then
                bad "$name: $rel:$order_line order is not an integer" \
                    "order: $order_val -- write a whole number, the page's place inside its section"
                file_bad=1
            fi
        fi

        if [ "$file_bad" -eq 0 ]; then
            printf '%s\t%s\t%s\t%s\n' "$section_val" "$order_val" "$rel" "$order_line" >> "$work/orders.tsv"
            ok "$name: $rel ($section_val, order $order_val)"
        fi
    done < "$work/files.txt"

    cut -f1,2 "$work/orders.tsv" | LC_ALL=C sort | uniq -d > "$work/dup-orders.txt"
    while IFS=$'\t' read -r section order; do
        [ -n "$section" ] || continue
        where=$(awk -F'\t' -v s="$section" -v o="$order" \
            '$1 == s && $2 == o { printf "%s%s:%s", sep, $3, $4; sep = ", " }' \
            "$work/orders.tsv")
        bad "$name: section \"$section\" order $order is used more than once" \
            "$where -- (section, order) must be unique so every page has one place in the sidebar"
    done < "$work/dup-orders.txt"
}

# ---- Tandem fences --------------------------------------------------------

# Every ```tandem fence in a file: "<first line>\t<last line>\t<kind>".
# A fence that never closes is reported with kind "unclosed".
blocks_in() {
    awk '
        /^```tandem-refused([ \t]|$)/ { inb = 1; kind = "refused"; start = NR + 1; next }
        /^```tandem([ \t]|$)/ { inb = 1; kind = "compile"; start = NR + 1; next }
        inb && /^```[ \t]*$/ {
            printf "%d\t%d\t%s\n", start, NR - 1, kind
            inb = 0
            next
        }
        END { if (inb) printf "%d\t%d\tunclosed\n", start, NR }
    ' "$1"
}

block_lines() {
    awk -v s="$2" -v e="$3" 'NR >= s && NR <= e' "$1"
}

check_blocks() {
    name=blocks
    wanted "$name" || return

    total=0; compiled=0; schematic=0; refused=0; stated_ok=0
    while IFS= read -r f; do
        [ -n "$f" ] || continue
        rel=${f#"$docsdir"/}
        blocks_in "$f" > "$work/blocks.txt"
        while IFS=$'\t' read -r start end kind; do
            [ -n "$start" ] || continue
            total=$((total + 1))
            if [ "$kind" = unclosed ]; then
                bad "$name: $rel:$start fence is never closed" \
                    "a \`\`\`tandem fence opened here has no closing \`\`\`"
                continue
            fi
            if [ "$kind" = refused ]; then
                block_lines "$f" "$start" "$end" > "$work/block.tdm"
                out=$("$tandem" check "$work/block.tdm" 2>&1)
                if [ -z "$out" ]; then
                    bad "$name: $rel:$start is marked refused and compiles" \
                        "$rel:$start carries a \`\`\`tandem-refused fence, and \`tandem check\` accepted it with no diagnostic -- the page claims a refusal the compiler does not perform"
                    continue
                fi
                refused=$((refused + 1))
                # A sample that states the refusal in a // comment must be
                # answered with that message, not merely with some diagnostic.
                stated=$(awk '
                    function trim(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s }
                    {
                        p = index($0, "//")
                        if (p == 0) next
                        s = trim(substr($0, p + 2))
                        if (s ~ /^(Type error:|Use after move:|Error:|Cannot )/ || s ~ /is not a keyword/) {
                            print s
                            exit
                        }
                    }
                ' "$work/block.tdm")
                if [ -n "$stated" ]; then
                    if printf '%s\n' "$out" | grep -Fq -- "$stated"; then
                        stated_ok=$((stated_ok + 1))
                    else
                        first=$(printf '%s\n' "$out" | head -1 | sed "s#$work/block.tdm#$rel:$start#")
                        bad "$name: $rel:$start states a refusal the compiler does not give" \
                            "$rel:$start states: $stated; the compiler answers: $first"
                    fi
                fi
                continue
            fi
            block_lines "$f" "$start" "$end" > "$work/block.tdm"
            out=$("$tandem" check "$work/block.tdm" 2>&1)
            if [ -z "$out" ]; then
                compiled=$((compiled + 1))
                continue
            fi
            # A sample that imports a module the reader is expected to have
            # (lib/sql/sql.tdm beside a project) cannot resolve from a temp
            # file; tests/docs.sh draws the same line for the repository docs.
            other=$(printf '%s\n' "$out" | grep -v 'Cannot find module' || true)
            if [ -z "$other" ]; then
                schematic=$((schematic + 1))
                continue
            fi
            first=$(printf '%s\n' "$other" | head -1 | sed "s#$work/block.tdm#$rel:$start#")
            bad "$name: $rel:$start tandem block does not compile" "$first"
        done < "$work/blocks.txt"
    done < "$work/files.txt"

    ok "$name: $total fences in the site docs -- $compiled compile, $schematic import a reader-supplied module, $refused refused ($stated_ok with the stated message)"
}

for g in $known_groups; do
    "check_$g"
done

printf '\n%d ok, %d failed, %d skipped\n' "$pass" "$fail" "$skip"
[ "$fail" -eq 0 ]
