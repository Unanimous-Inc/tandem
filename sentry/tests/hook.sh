#!/usr/bin/env bash
# The compiler's whole share of the integration, end to end: a program that dies
# of a faulting signal starts the reporter, and nothing else does -- a program
# that exits cleanly, throws, or is refused by the compiler, and any program at
# all on a machine that has not opted in.
#
# The reporter is replaced by a script that records its arguments, so this runs
# with no network, no real DSN and no real event.
set -u

root=$(cd "$(dirname "$0")/../.." && pwd)
work=${1:-$(mktemp -d "${TMPDIR:-/tmp}/tandem-sentry-hook.XXXXXX")}
mkdir -p "$work" || exit 1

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

# The opt-in, as an owner writes it: the switch and a DSN in one file.
opted="$work/opted"
mkdir -p "$opted/tandem"
cat >"$opted/tandem/sentry.conf" <<'CONF'
enabled = true
dsn = https://publickey@o0.ingest.invalid/4242
CONF
# A machine that never opted in has no config directory at all.
default="$work/default"
mkdir -p "$default"

fails=0
check() { # file, expectation (hook|nothing), config (opted|default)
    # The compiler starts the reporter and does not wait for it, so the call
    # arrives after `tandem run` returns: wait for it rather than race it. Each
    # case has its own log, so a late call cannot land in the next case.
    log="$work/calls.$1.$3"
    : >"$log"
    if [ "$3" = opted ]; then cfg="$opted"; else cfg="$default"; fi
    TANDEM_SENTRY_BIN="$work/record" HOOK_LOG="$log" XDG_CONFIG_HOME="$cfg" \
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
        printf 'FAIL: %s (%s) did not start the reporter (got: %s)\n' "$1" "$3" "${got:-nothing}" >&2
        ;;
    nothing)
        if [ -z "$got" ]; then return 0; fi
        printf 'FAIL: %s (%s) started the reporter (got: %s)\n' "$1" "$3" "$got" >&2
        ;;
    esac
    fails=$((fails + 1))
}

check fault.tdm hook opted
check fault.tdm nothing default
check fine.tdm nothing opted
check throw.tdm nothing opted
check broken.tdm nothing opted

[ "$fails" -eq 0 ]
