#!/usr/bin/env bash
# The site MDX checker's own test: fixture trees with a page that should pass
# and pages that should fail, so a check that quietly stops working is caught
# here rather than in a pull request that edited a sample.
#
#   ./tests/site-docs-selftest.sh

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
checker=$here/site-docs.sh
tandem=${TANDEM:-$root/bin/tandem}

if [ ! -x "$tandem" ]; then
    echo "tests/site-docs-selftest.sh: build the compiler first (make)" >&2
    exit 2
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

pass=0
fail=0

# expect <label> <want-exit> <want-text> <docs-dir> [filter]
expect() {
    label=$1 want=$2 pattern=$3 dir=$4 filter=${5:-}
    out=$(SITE_DOCS_DIR="$dir" DOCS_QUIET=1 "$checker" $filter 2>&1)
    rc=$?
    if [ "$rc" != "$want" ]; then
        fail=$((fail + 1))
        printf 'FAIL  %s: exit %s, want %s\n' "$label" "$rc" "$want"
        printf '%s\n' "$out" | sed 's/^/        /'
        return
    fi
    if [ -n "$pattern" ] && ! printf '%s\n' "$out" | grep -qF -- "$pattern"; then
        fail=$((fail + 1))
        printf 'FAIL  %s: output does not contain: %s\n' "$label" "$pattern"
        printf '%s\n' "$out" | sed 's/^/        /'
        return
    fi
    pass=$((pass + 1))
    printf 'ok    %s\n' "$label"
}

# ---- the fixture that must pass ------------------------------------------

good=$tmp/good
mkdir -p "$good/start" "$good/lang"
cat > "$good/start/hello.mdx" <<'EOF'
---
title: "Hello"
description: "A page that compiles."
section: "Start"
order: 1
---

```tandem
const greeting = "hi";
println(greeting);
```

```tandem-refused
let n: u8 = 256;   // Type error: 'n' expects u8 but the value 256 is out of range
```
EOF
cat > "$good/lang/types.mdx" <<'EOF'
---
title: "Types"
description: "A second section."
section: "Language"
order: 1
---

```tandem
const total: f64 = 1.5;
println(total);
```
EOF

expect "a good tree passes" 0 "0 failed" "$good"
expect "a missing directory skips cleanly" 0 "skipped" "$tmp/absent"

# ---- frontmatter the checker must refuse ---------------------------------

missing=$tmp/missing-key
mkdir -p "$missing/start"
cat > "$missing/start/page.mdx" <<'EOF'
---
title: "No order"
description: "Missing the order field."
section: "Start"
---
EOF
expect "a missing key fails" 1 "has no order" "$missing"

nonint=$tmp/non-integer
mkdir -p "$nonint/start"
cat > "$nonint/start/page.mdx" <<'EOF'
---
title: "Bad order"
description: "Order is a word."
section: "Start"
order: first
---
EOF
expect "a non-integer order fails" 1 "order is not an integer" "$nonint"

empty=$tmp/empty-title
mkdir -p "$empty/start"
cat > "$empty/start/page.mdx" <<'EOF'
---
title: ""
description: "Empty title."
section: "Start"
order: 1
---
EOF
expect "an empty title fails" 1 "title is empty" "$empty"

nofm=$tmp/no-frontmatter
mkdir -p "$nofm/start"
cat > "$nofm/start/page.mdx" <<'EOF'
# No frontmatter here

Just prose.
EOF
expect "a file without frontmatter fails" 1 "has no frontmatter" "$nofm"

dupe=$tmp/duplicate-order
mkdir -p "$dupe/start"
cat > "$dupe/start/page-a.mdx" <<'EOF'
---
title: "First"
description: "Takes slot one."
section: "Start"
order: 1
---
EOF
cat > "$dupe/start/page-b.mdx" <<'EOF'
---
title: "Second"
description: "Also takes slot one."
section: "Start"
order: 1
---
EOF
expect "a duplicate (section, order) fails" 1 "used more than once" "$dupe"
expect "a duplicate names both files" 1 "start/page-a.mdx:5, start/page-b.mdx:5" "$dupe"

# ---- samples the checker must refuse -------------------------------------

badsample=$tmp/bad-sample
mkdir -p "$badsample/start"
cat > "$badsample/start/page.mdx" <<'EOF'
---
title: "Bad sample"
description: "A sample the compiler refuses."
section: "Start"
order: 1
---

```tandem
let x: i64 = "text";
```
EOF
expect "a broken tandem sample fails" 1 "tandem block does not compile" "$badsample"
expect "a broken tandem sample names the line and the compiler's message" 1 \
    "page.mdx:9:1:1: Type error: 'x' expects i64 but got string" "$badsample"

compiles=$tmp/refused-compiles
mkdir -p "$compiles/start"
cat > "$compiles/start/page.mdx" <<'EOF'
---
title: "Refused that compiles"
description: "Claims a refusal the compiler does not perform."
section: "Start"
order: 1
---

```tandem-refused
const x = 1;
```
EOF
expect "a tandem-refused fence that compiles fails" 1 "is marked refused and compiles" "$compiles"

mismatch=$tmp/refused-mismatch
mkdir -p "$mismatch/start"
cat > "$mismatch/start/page.mdx" <<'EOF'
---
title: "Wrong refusal"
description: "States a diagnostic the compiler does not give."
section: "Start"
order: 1
---

```tandem-refused
let n: u8 = 256;   // Type error: something else entirely
```
EOF
expect "a tandem-refused fence with the wrong stated message fails" 1 \
    "states a refusal the compiler does not give" "$mismatch"

unclosed=$tmp/unclosed-fence
mkdir -p "$unclosed/start"
cat > "$unclosed/start/page.mdx" <<'EOF'
---
title: "Unclosed"
description: "A fence with no closing line."
section: "Start"
order: 1
---

```tandem
const x = 1;
EOF
expect "an unclosed tandem fence fails" 1 "fence is never closed" "$unclosed"

schematic=$tmp/schematic-import
mkdir -p "$schematic/start"
cat > "$schematic/start/page.mdx" <<'EOF'
---
title: "Imports a module"
description: "The reader supplies the module."
section: "Start"
order: 1
---

```tandem
import { add } from "../lib/geometry.tdm";
println(add(1, 2));
```
EOF
expect "a sample importing a reader-supplied module passes" 0 \
    "0 failed" "$schematic"

printf '\n%d ok, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
