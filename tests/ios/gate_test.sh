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

check new run "-l -c exec env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 nexus-server new --client window-0123456789abcdef --next 12" \
    "$(line env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 nexus-server new --client window-0123456789abcdef --next 12)"
check history run "-l -c exec env NEXUS_STATE_FORMAT=5 nexus-server history-page 3 1 40" \
    "$(line env NEXUS_STATE_FORMAT=5 nexus-server history-page 3 1 40)"
check bare run "-l -c exec nexus-server new" "$(line nexus-server new)"
accept() {
    name=$1
    shift
    check "$name" run "-l -c exec $*" "$(line "$@")"
}
reject() {
    name=$1
    shift
    check "$name" refuse "" "$(line "$@")"
}
client=window-0123456789abcdef
hello=$(printf '%01024d' 0)
accept longest_hello env NEXUS_STATE_FORMAT=4 NEXUS_HELLO="$hello" nexus-server new
reject long_hello env NEXUS_STATE_FORMAT=4 NEXUS_HELLO="${hello}00" nexus-server new
reject legacy_hello env NEXUS_STATE_FORMAT=3 NEXUS_HELLO=aa nexus-server new
accept format_10 env NEXUS_STATE_FORMAT=10 NEXUS_HELLO=aa nexus-server new
accept format_39 env NEXUS_STATE_FORMAT=39 NEXUS_HELLO=aa nexus-server new
reject leading_colon env NEXUS_UDP_ADDRESS=:1::2 nexus-server new
reject trailing_colon env NEXUS_UDP_ADDRESS=1::2: nexus-server new
accept loopback env NEXUS_UDP_ADDRESS=::1 nexus-server new
accept full env NEXUS_UDP_ADDRESS=2001:db8:1:2:3:4:5:6 nexus-server new
reject incomplete env NEXUS_UDP_ADDRESS=2001:db8:1:2:3:4:5 nexus-server new
reject overfull env NEXUS_UDP_ADDRESS=2001:db8:1:2:3:4:5::6 nexus-server new
reject client_width nexus-server new --client window-0123456789abcde --next 1
reject client_digits nexus-server new --client window-0123456789abcdeg --next 1
accept initial env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_UDP_ADDRESS=192.0.2.1 nexus-server new --client "$client" --next 1
accept redial env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 NEXUS_UDP_ADDRESS=2001:db8::2 nexus-server new --client "$client" --next 12
accept mapped env NEXUS_UDP_ADDRESS=::ffff:192.0.2.1 nexus-server new
accept first_page nexus-server history-page 3 0 0
accept last_page nexus-server history-page 18446744073709551615 1 18446744073709551615
reject extra nexus-server new extra
reject missing_next nexus-server new --client "$client"
reject reordered nexus-server new --next 1 --client "$client"
reject client nexus-server new --client window-abc --next 1
reject zero_next nexus-server new --client "$client" --next 0
reject extra_next nexus-server new --client "$client" --next 1 extra
reject missing_page nexus-server history-page 1 2
reject extra_page nexus-server history-page 1 2 3 4
reject signed_page nexus-server history-page 1 -1 0
reject page_text nexus-server history-page 1 0 abc
reject overflow nexus-server history-page 1 0 18446744073709551616
reject empty_env env nexus-server new
reject unknown env NEXUS_OTHER=1 nexus-server new
reject repeated env NEXUS_STATE_FORMAT=5 NEXUS_STATE_FORMAT=5 nexus-server new
reject order env NEXUS_ASK_RUNNING=1 NEXUS_STATE_FORMAT=5 nexus-server new
reject flag env NEXUS_ASK_RUNNING=0 nexus-server new
reject bad_format env NEXUS_STATE_FORMAT=4294967296 nexus-server new
reject odd_hello env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=abc nexus-server new
reject bad_hello env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=gh nexus-server new
reject ipv4 env NEXUS_UDP_ADDRESS=192.0.2.256 nexus-server new
reject ipv6 env NEXUS_UDP_ADDRESS=2001::db8::1 nexus-server new
reject hostname env NEXUS_UDP_ADDRESS=example.invalid nexus-server new
check "another program" refuse "" "$(line rm -rf /tmp/x)"
check "a semicolon" refuse "" "$(line nexus-server 'new;id')"
check "a substitution" refuse "" "$(line nexus-server new '$(id)')"
check "a variable not nexus's" refuse "" "$(line env PATH=/tmp nexus-server new)"
check "another verb" refuse "" "$(line nexus-server stop)"
check "another program with the verb" refuse "" "$(line rm new)"
check "a shell" refuse "" "bash"
check "a quote in a word" refuse "" "$(line nexus-server new "a'b")"
check "more after the line" refuse "" "$(line nexus-server new); id"
check "nothing" refuse "" ""

[ $failures -eq 0 ] || { echo "gate_test: $failures failed"; exit 1; }
echo "gate_test: all passed"
