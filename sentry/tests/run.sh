#!/usr/bin/env bash
# The crash reporter's own tests (docs/sentry.md).
#
# No network: every case runs with a `curl` first on PATH that records what it
# was asked to send and answers 200, so a case can prove that curl was not run
# at all where nothing should be sent. No real event is ever produced, and no
# DSN here is a real one.
#
# What is checked is the contract the reporter keeps: it sends nothing until its
# owner turns it on, the kill switch and the rate limit stop it, a signal that is
# not a fault is not a crash, the event carries the signal and a random install
# id and nothing else, and the compiler's fault hook starts it for a fatal fault
# on an opted-in machine and for nothing else.
set -u

root=$(cd "$(dirname "$0")/../.." && pwd)
reporter="$root/bin/tandem-sentry"
version=$(tr -d '[:space:]' <"$root/VERSION")

if [ ! -x "$reporter" ]; then
    echo "run.sh: build the reporter first (make, or make -C sentry)" >&2
    exit 1
fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/tandem-sentry-test.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT

pass=0
fail=0
ok() { pass=$((pass + 1)); }
bad() {
    fail=$((fail + 1))
    printf 'FAIL: %s\n' "$1" >&2
}

# A `curl` that talks to nobody: it records its arguments, the config it was
# given and the body that config points at, then answers $CURL_ANSWER (200 by
# default) or fails with $CURL_STATUS.
mkdir -p "$tmp/bin"
cat >"$tmp/bin/curl" <<'CURL'
#!/bin/sh
n=$(cat "$CURL_LOG.count" 2>/dev/null || echo 0)
n=$((n + 1))
printf '%s' "$n" >"$CURL_LOG.count"
printf '%s\n' "$@" >"$CURL_LOG.args.$n"
cat >"$CURL_LOG.config.$n"
body=$(sed -n 's/^data-binary = "@\(.*\)"$/\1/p' "$CURL_LOG.config.$n")
[ -n "$body" ] && cp "$body" "$CURL_LOG.body.$n"
# A case can make the first attempt fail and the retry succeed.
if [ "${CURL_FAIL_FIRST:-}" = 1 ] && [ "$n" = 1 ]; then exit 7; fi
printf '%s' "$CURL_ANSWER"
exit "$CURL_STATUS"
CURL
chmod +x "$tmp/bin/curl"
CURL_ANSWER=200

# A DSN that is not a real one. Nothing is ever sent to it: `curl` is the
# recording script above.
DSN='https://publickey@o0.ingest.invalid/4242'

# Every case gets its own config directory, so the install id and the rate limit
# start empty and cannot leak between cases.
case_dir=""
new_case() {
    case_dir="$tmp/case-$1"
    mkdir -p "$case_dir"
    unset TANDEM_SENTRY_DSN TANDEM_SENTRY_OFF TANDEM_SENTRY_CONFIG TANDEM_SENTRY_SPOOL
    unset CURL_STATUS CURL_FAIL_FIRST
    export XDG_CONFIG_HOME="$case_dir"
    export CURL_LOG="$case_dir/curl"
}

# The opt-in, as an owner writes it.
optin() { # optional dsn
    mkdir -p "$XDG_CONFIG_HOME/tandem"
    printf 'enabled = true\n' >"$XDG_CONFIG_HOME/tandem/sentry.conf"
    if [ -n "${1-}" ]; then printf 'dsn = %s\n' "$1" >>"$XDG_CONFIG_HOME/tandem/sentry.conf"; fi
}

report() {
    PATH="$tmp/bin:$PATH" XDG_CONFIG_HOME="$XDG_CONFIG_HOME" CURL_LOG="$CURL_LOG" \
        CURL_ANSWER="$CURL_ANSWER" CURL_STATUS="${CURL_STATUS:-0}" \
        CURL_FAIL_FIRST="${CURL_FAIL_FIRST:-}" \
        "$reporter" "$@" 2>"$case_dir/stderr"
}

sent() { [ -f "$CURL_LOG.count" ] && [ "$(cat "$CURL_LOG.count")" -gt 0 ]; }
spooled() { ls "$case_dir/spool" 2>/dev/null | wc -l | tr -d ' '; }
envelope() { cat "$case_dir"/spool/*.envelope 2>/dev/null; }

# ---- nothing happens until an owner turns it on -------------------------

new_case untouched
report report --signal 11
if sent; then bad "a machine with no config sent a report"; else ok; fi
if [ -e "$XDG_CONFIG_HOME/tandem" ]; then bad "the reporter made a config directory nobody asked for"; else ok; fi

new_case dsn-only
TANDEM_SENTRY_DSN="$DSN" report report --signal 11
if sent; then bad "a DSN in the environment alone turned reporting on"; else ok; fi

new_case enabled-only
optin
report report --signal 11
if sent; then bad "enabled = true with no DSN sent a report"; else ok; fi

new_case enabled-false
mkdir -p "$XDG_CONFIG_HOME/tandem"
printf 'enabled = false\ndsn = %s\n' "$DSN" >"$XDG_CONFIG_HOME/tandem/sentry.conf"
report report --signal 11
if sent; then bad "enabled = false with a DSN sent a report"; else ok; fi

# ---- on, once the owner opts in -----------------------------------------

new_case opted
optin "$DSN"
report report --signal 11
if sent; then ok; else bad "an opted-in machine did not report a fatal fault"; fi
if grep -q 'url = "https://o0.ingest.invalid/api/4242/envelope/"' "$CURL_LOG.config.1"; then ok; else bad "the envelope endpoint is wrong"; fi
if grep -q 'sentry_key=publickey' "$CURL_LOG.config.1"; then ok; else bad "the auth header is wrong"; fi
if grep -q 'publickey' "$CURL_LOG.args.1"; then bad "the DSN's key is on curl's command line"; else ok; fi
if [ "$(wc -l <"$CURL_LOG.body.1" | tr -d ' ')" = 3 ]; then ok; else bad "the envelope is not three lines"; fi
if grep -q '"type":"SIGSEGV"' "$CURL_LOG.body.1"; then ok; else bad "the event does not name the signal"; fi

# The environment overrides where a report goes.
new_case dsn-override
optin 'https://other@o0.ingest.invalid/1'
TANDEM_SENTRY_DSN="$DSN" report report --signal 11
if grep -q 'o0.ingest.invalid/api/4242/envelope/' "$CURL_LOG.config.1"; then ok; else bad "TANDEM_SENTRY_DSN did not override the file's DSN"; fi

# ---- the kill switch -----------------------------------------------------

new_case off-env
optin "$DSN"
TANDEM_SENTRY_OFF=1 report report --signal 11
if sent; then bad "TANDEM_SENTRY_OFF did not stop the report"; else ok; fi

new_case off-empty-dsn
optin "$DSN"
TANDEM_SENTRY_DSN= report report --signal 11
if sent; then bad "an empty TANDEM_SENTRY_DSN did not stop the report"; else ok; fi

# ---- a signal that is not a fault is not a crash -------------------------

new_case not-a-crash
optin "$DSN"
report report --signal 15
if sent; then bad "SIGTERM was reported as a crash"; else ok; fi
report report --signal 2
if sent; then bad "SIGINT was reported as a crash"; else ok; fi

# ---- a DSN that is not one ----------------------------------------------

new_case bad-dsn
optin 'not://a dsn@all'
report report --signal 11
if sent; then bad "a malformed DSN reached the transport"; else ok; fi
if grep -q 'not a Sentry DSN' "$case_dir/stderr"; then ok; else bad "a malformed DSN said nothing"; fi
if grep -q 'a dsn' "$case_dir/stderr"; then bad "the malformed DSN's text was echoed"; else ok; fi

# ---- the rate limit ------------------------------------------------------

new_case rate
optin "$DSN"
report report --signal 11
if sent; then ok; else bad "the first report was not sent"; fi
before=$(cat "$CURL_LOG.count")
report report --signal 11
if [ "$(cat "$CURL_LOG.count")" = "$before" ]; then ok; else bad "a second report went out inside the hour"; fi
if [ -f "$XDG_CONFIG_HOME/tandem/sentry.state" ]; then ok; else bad "the rate limit was not recorded"; fi

# ---- the install id ------------------------------------------------------

new_case install
optin "$DSN"
report report --signal 11
id1=$(cat "$XDG_CONFIG_HOME/tandem/install-id" 2>/dev/null)
case "$id1" in
[0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]) ok ;;
*) bad "no 16-character install id was written" ;;
esac
if grep -qF "\"tandem.install\":\"$id1\"" "$CURL_LOG.body.1"; then ok; else bad "the event does not carry the install id"; fi
"$reporter" --rotate-install-id >/dev/null 2>&1
id2=$(cat "$XDG_CONFIG_HOME/tandem/install-id" 2>/dev/null)
if [ -n "$id2" ] && [ "$id1" != "$id2" ]; then ok; else bad "--rotate-install-id did not change the id"; fi

# ---- what an event may contain ------------------------------------------

new_case contents
optin "$DSN"
report report --signal 6
body="$(cat "$CURL_LOG.body.1" 2>/dev/null)"
if [ -z "$body" ]; then
    bad "nothing was sent for the contents check"
else
    keys=$(grep -o '"[a-z_.]*":' <<<"$body" | sort -u | tr -d '":' | tr '\n' ' ')
    unexpected=""
    for k in $keys; do
        case "$k" in
        event_id | timestamp | platform | level | release | sdk | name | version | \
            fingerprint | tags | tandem.signal | tandem.install | exception | values | \
            type | value | mechanism | handled | synthetic | sent_at | content_type) ;;
        *) unexpected="$unexpected $k" ;;
        esac
    done
    if [ -z "$unexpected" ]; then ok; else bad "the event carries fields it must not:$unexpected"; fi
    # The envelope's second line is a MIME type and has a slash in it; the event
    # is the third line.
    event=$(printf '%s' "$body" | sed -n 3p)
    case "$event" in
    *"/"*) bad "the event contains a path" ;;
    *) ok ;;
    esac
    if grep -qF "$(hostname)" <<<"$event"; then bad "the event names the host"; else ok; fi
    if [ -n "${USER-}" ] && grep -qF "$USER" <<<"$event"; then bad "the event names the user"; else ok; fi
    if grep -qF "$HOME" <<<"$event"; then bad "the event names a home path"; else ok; fi
fi

# ---- one retry, and one line only when both fail ------------------------

new_case retry
optin "$DSN"
CURL_FAIL_FIRST=1 report report --signal 11
if [ "$(cat "$CURL_LOG.count")" = 2 ]; then ok; else bad "a failed send was not retried exactly once"; fi
if [ -s "$case_dir/stderr" ]; then bad "a retry that worked still printed a line"; else ok; fi

new_case retry-fails
optin "$DSN"
CURL_STATUS=7 report report --signal 11
if [ "$(cat "$CURL_LOG.count")" = 2 ]; then ok; else bad "a failing send was not tried twice"; fi
lines=$(grep -c 'tandem-sentry: the report was not sent' "$case_dir/stderr" || true)
if [ "$lines" = 1 ]; then ok; else bad "a failing send printed $lines lines instead of one"; fi

# ---- the spool takes the bytes and opens no socket ----------------------

new_case spool
optin "$DSN"
TANDEM_SENTRY_SPOOL="$case_dir/spool" report report --signal 11
if sent; then bad "spooling still called curl"; else ok; fi
if [ "$(spooled)" = 1 ]; then ok; else bad "nothing was spooled"; fi
if grep -q '"type":"SIGSEGV"' <<<"$(envelope)"; then ok; else bad "the spooled event does not name the signal"; fi

# ---- the version is the one version ------------------------------------

new_case version
if [ "$("$reporter" --version)" = "tandem-sentry $version" ]; then ok; else bad "--version is not 'tandem-sentry $version'"; fi

# ---- the compiler's fault hook -----------------------------------------

if [ -x "$root/bin/tandem" ]; then
    if bash "$root/sentry/tests/hook.sh" "$tmp/hook"; then pass=$((pass + 1)); else bad "the compiler's fault hook"; fi
else
    printf 'sentry: no bin/tandem, so the fault hook was not tested\n'
fi

printf 'sentry: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
