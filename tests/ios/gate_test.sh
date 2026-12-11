#!/bin/sh
# tools/nexus-ios-gate, the forced command of an iPhone's or iPad's ssh key: the lines the app's link sends run, as
# their words; anything else is refused with status 126. SHELL is /bin/echo, so a line that runs prints its words and
# nothing is run. The lines are quoted as src/link/bootstrap.cpp remoteLine quotes them.
#
# Usage: sh tests/ios/gate_test.sh tools/nexus-ios-gate
set -u
gate=$1
failures=0

quote() {   # one word, as bootstrap.cpp quoted(): in single quotes, each ' as '\''
    printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}
line() {    # exec "$SHELL" -l -c <the quoted words, quoted again>
    inner=""
    for w in "$@"; do inner="$inner${inner:+ }$(quote "$w")"; done
    printf 'exec "$SHELL" -l -c %s' "$(quote "$inner")"
}
check() {   # NAME WANT(run|refuse) EXPECTED_OUTPUT LINE
    out=$(SHELL=/bin/echo SSH_ORIGINAL_COMMAND="$4" sh "$gate" 2>&1)
    status=$?
    if [ "$2" = run ] && { [ $status -ne 0 ] || [ "$out" != "$3" ]; }; then
        echo "FAIL $1: wanted it run as [$3], got status $status [$out]"
        failures=$((failures + 1))
    elif [ "$2" = refuse ] && { [ $status -ne 126 ] || [ "${out#nexus-ios-gate: }" = "$out" ]; }; then
        echo "FAIL $1: wanted it refused, got status $status [$out]"
        failures=$((failures + 1))
    else
        echo "ok   $1"
    fi
}
check_locale() { # LOCALE NAME WANT(run|refuse) EXPECTED_OUTPUT LINE
    out=$(LC_ALL="$1" SHELL=/bin/echo SSH_ORIGINAL_COMMAND="$5" sh "$gate" 2>&1)
    status=$?
    if [ "$3" = run ] && { [ $status -ne 0 ] || [ "$out" != "$4" ]; }; then
        echo "FAIL $2 ($1): wanted it run as [$4], got status $status [$out]"
        failures=$((failures + 1))
    elif [ "$3" = refuse ] && { [ $status -ne 126 ] || [ "${out#nexus-ios-gate: }" = "$out" ]; }; then
        echo "FAIL $2 ($1): wanted it refused, got status $status [$out]"
        failures=$((failures + 1))
    else
        echo "ok   $2 ($1)"
    fi
}

# Positive cases: exact bootstrapCommand / remoteLine and history-page shapes
check new run "-l -c exec env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 nexus-server new --client window-0123456789abcdef --next 12"     "$(line env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 nexus-server new --client window-0123456789abcdef --next 12)"
check "all 4 allowed env vars + ipv4" run "-l -c exec env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 NEXUS_UDP_ADDRESS=100.76.29.55 nexus-server new --client c1 --next 1"     "$(line env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 NEXUS_UDP_ADDRESS=100.76.29.55 nexus-server new --client c1 --next 1)"
check "ipv6 NEXUS_UDP_ADDRESS" run "-l -c exec env NEXUS_ASK_RUNNING=1 NEXUS_UDP_ADDRESS=fd7a:115c:a1e0::1 nexus-server new"     "$(line env NEXUS_ASK_RUNNING=1 NEXUS_UDP_ADDRESS=fd7a:115c:a1e0::1 nexus-server new)"
check history run "-l -c exec env NEXUS_STATE_FORMAT=5 nexus-server history-page 3 1 40"     "$(line env NEXUS_STATE_FORMAT=5 nexus-server history-page 3 1 40)"
check "history zero offset" run "-l -c exec nexus-server history-page 3 1 0"     "$(line nexus-server history-page 3 1 0)"
check bare run "-l -c exec nexus-server new" "$(line nexus-server new)"

# Negative cases: programs, quoting, env allowlist, hostile argument shapes (EDGE-3)
check "another program" refuse "" "$(line rm -rf /tmp/x)"
check "a semicolon" refuse "" "$(line nexus-server 'new;id')"
check "a substitution" refuse "" "$(line nexus-server new '$(id)')"
check "a variable not nexus's" refuse "" "$(line env PATH=/tmp nexus-server new)"
check "env without variable" refuse "" "$(line env nexus-server new)"
check "allowed var then PATH" refuse "" "$(line env NEXUS_STATE_FORMAT=5 PATH=/tmp nexus-server new)"
check "disallowed NEXUS_SERVICE_ENV_PATH" refuse "" "$(line env NEXUS_SERVICE_ENV_PATH=/tmp/evil nexus-server new)"
check "disallowed NEXUS_SANDBOX_BIN" refuse "" "$(line env NEXUS_SANDBOX_BIN=/tmp/evil nexus-server new)"
check "disallowed NEXUS_WALL_EXEC" refuse "" "$(line env NEXUS_WALL_EXEC=/tmp/evil nexus-server new)"
check "invalid NEXUS_STATE_FORMAT non-digit" refuse "" "$(line env NEXUS_STATE_FORMAT=abc nexus-server new)"
check "invalid NEXUS_STATE_FORMAT zero" refuse "" "$(line env NEXUS_STATE_FORMAT=0 nexus-server new)"
check "invalid NEXUS_HELLO non-hex" refuse "" "$(line env NEXUS_HELLO=zzzz nexus-server new)"
check "invalid NEXUS_HELLO odd length" refuse "" "$(line env NEXUS_HELLO=0a0 nexus-server new)"
check "invalid NEXUS_ASK_RUNNING value" refuse "" "$(line env NEXUS_ASK_RUNNING=2 nexus-server new)"
check "invalid NEXUS_UDP_ADDRESS hostname" refuse "" "$(line env NEXUS_UDP_ADDRESS=evil.host nexus-server new)"
check "another verb" refuse "" "$(line nexus-server stop)"
check "vault-window verb refused" refuse "" "$(line nexus-server vault-window 1 emma s get)"
check "reply-image verb refused" refuse "" "$(line nexus-server reply-image 1 /etc/passwd)"
check "another program with the verb" refuse "" "$(line rm new)"
check "a shell" refuse "" "bash"
check "a quote in a word" refuse "" "$(line nexus-server new "a'b")"
check "more after the line" refuse "" "$(line nexus-server new); id"
check "nothing" refuse "" ""
check "invalid NEXUS_ var with slash" refuse "" "$(line env NEXUS_A/B=1 nexus-server new)"
check "invalid NEXUS_ var with hyphen" refuse "" "$(line env NEXUS_A-B=1 nexus-server new)"
check "invalid NEXUS_ var with lowercase" refuse "" "$(line env NEXUS_low=1 nexus-server new)"
check "invalid NEXUS_ var with umlaut" refuse "" "$(line env NEXUS_Ä=1 nexus-server new)"
check "trailing space" refuse "" "$(printf 'exec "$SHELL" -l -c %s' "$(quote "$(quote nexus-server) $(quote new) ")")"

# Hostile argument shapes for new and history-page (EDGE-3)
check "new --dir /tmp/evil refused" refuse "" "$(line nexus-server new --dir /tmp/evil)"
check "new --client without --next refused" refuse "" "$(line nexus-server new --client window-1)"
check "new --next without --client refused" refuse "" "$(line nexus-server new --next 1)"
check "new --next zero refused" refuse "" "$(line nexus-server new --client window-1 --next 0)"
check "new --client with slash refused" refuse "" "$(line nexus-server new --client ../evil --next 1)"
check "new extra arg refused" refuse "" "$(line nexus-server new --client window-1 --next 1 --dir /tmp/evil)"
check "new arbitrary flag refused" refuse "" "$(line nexus-server new --help)"
check "history-page missing args refused" refuse "" "$(line nexus-server history-page)"
check "history-page too few args refused" refuse "" "$(line nexus-server history-page 3 1)"
check "history-page too many args refused" refuse "" "$(line nexus-server history-page 3 1 40 99)"
check "history-page --dir /tmp/evil refused" refuse "" "$(line nexus-server history-page --dir /tmp/evil 3 1)"
check "history-page non-digit refused" refuse "" "$(line nexus-server history-page 3 abc 40)"

# Locale-independence checks (UTF-8 collation must not admit lowercase or accented letters)
for loc_val in en_US.UTF-8 C.UTF-8 C; do
    check_locale "$loc_val" "utf8 valid new" run "-l -c exec env NEXUS_STATE_FORMAT=5 nexus-server new --client window-1 --next 1"         "$(line env NEXUS_STATE_FORMAT=5 nexus-server new --client window-1 --next 1)"
    check_locale "$loc_val" "utf8 refuses NEXUS_low=1" refuse "" "$(line env NEXUS_low=1 nexus-server new)"
    check_locale "$loc_val" "utf8 refuses NEXUS_Ä=1" refuse "" "$(line env NEXUS_Ä=1 nexus-server new)"
    check_locale "$loc_val" "utf8 refuses client with Ä" refuse "" "$(line nexus-server new --client c_Ä --next 1)"
done

[ $failures -eq 0 ] || { echo "gate_test: $failures failed"; exit 1; }
echo "gate_test: all passed"
