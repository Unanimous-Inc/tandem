#!/usr/bin/env bash
# The compiler's whole share of the integration, end to end: a program that dies
# of a faulting signal starts the reporter, and a program that exits cleanly,
# throws, or is refused by the compiler starts nothing.
#
# The reporter is replaced by a script that records its arguments, so this runs
# with no network, no DSN and no real event.
set -u

root=$(cd "$(dirname "$0")/../.." && pwd)
work=${1:-$(mktemp -d "${TMPDIR:-/tmp}/tandem-sentry-hook.XXXXXX")}
mkdir -p "$work" || exit 1
: >"$work/calls"

cat >"$work/record" <<'REC'
#!/bin/sh
printf '%s\n' "$*" >>"$HOOK_LOG"
REC
chmod +x "$work/record"

cat >"$work/fault.tdm" <<'EOF'
println("about to die");
os.raise("SIGSEGV");
EOF

cat >"$work/fine.tdm" <<'EOF'
println("fine");
EOF

cat >"$work/throw.tdm" <<'EOF'
throw new Error("nope");
EOF

cat >"$work/broken.tdm" <<'EOF'
let x: number = ;
EOF

fails=0
check() { # file, expectation: "hook" or "nothing"
    # The compiler starts the reporter and does not wait for it, so the call
    # arrives after `tandem run` returns: wait for it rather than race it. Each
    # case has its own log, so a late call cannot land in the next case.
    log="$work/calls.$1"
    : >"$log"
    TANDEM_SENTRY_BIN="$work/record" HOOK_LOG="$log" \
        XDG_CONFIG_HOME="$work/cfg" \
        "$root/bin/tandem" run "$work/$1" >/dev/null 2>&1
    for _ in 1 2 3 4 5 6; do
        [ -s "$log" ] && break
        sleep 0.5
    done
    [ "$2" = nothing ] && sleep 1
    got=$(cat "$log")
    case "$2" in
    hook)
        if [ "$got" = "report --signal 11" ]; then return 0; fi
        printf 'FAIL: %s did not start the reporter (got: %s)\n' "$1" "${got:-nothing}" >&2
        ;;
    nothing)
        if [ -z "$got" ]; then return 0; fi
        printf 'FAIL: %s started the reporter (got: %s)\n' "$1" "$got" >&2
        ;;
    esac
    fails=$((fails + 1))
}

check fault.tdm hook
check fine.tdm nothing
check throw.tdm nothing
check broken.tdm nothing

[ "$fails" -eq 0 ]
