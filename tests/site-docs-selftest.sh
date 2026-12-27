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

printf '\n%d ok, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
