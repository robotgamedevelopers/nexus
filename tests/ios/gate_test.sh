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
    printf "'%s'" "$(printf '%s' "$1" | LC_ALL=C sed "s/'/'\\\\''/g")"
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

lcheck() {  # LOCALE_ASSIGNMENT... -- NAME WANT EXPECTED LINE: as check, under /bin/bash (3.2 on macOS) with these locale variables
    envs=""
    while [ "$1" != -- ]; do envs="$envs $1"; shift; done
    shift
    out=$(env $envs SHELL=/bin/echo SSH_ORIGINAL_COMMAND="$4" /bin/bash "$gate" 2>&1)
    status=$?
    if [ "$2" = run ] && { [ $status -ne 0 ] || [ "$out" != "$3" ]; }; then
        echo "FAIL $1 ($envs): wanted it run as [$3], got status $status [$out]"
        failures=$((failures + 1))
    elif [ "$2" = refuse ] && { [ $status -ne 126 ] || [ "${out#nexus-ios-gate: }" = "$out" ]; }; then
        echo "FAIL $1 ($envs): wanted it refused, got status $status [$out]"
        failures=$((failures + 1))
    else
        echo "ok   $1 ($envs)"
    fi
}

check new run "-l -c exec env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 nexus-server new --client window-0123456789abcdef --next 12" \
    "$(line env NEXUS_STATE_FORMAT=5 NEXUS_HELLO=0a0b NEXUS_ASK_RUNNING=1 nexus-server new --client window-0123456789abcdef --next 12)"
check history run "-l -c exec env NEXUS_STATE_FORMAT=5 nexus-server history-page 3 1 40" \
    "$(line env NEXUS_STATE_FORMAT=5 nexus-server history-page 3 1 40)"
check bare run "-l -c exec nexus-server new" "$(line nexus-server new)"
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
# The link's own shapes only (audit r2, supply): the iPhone's key never names the server's directory, another variable,
# or an argument the link does not send. `new --dir` started a server, as the login, on a directory anyone could write.
check "the udp address" run "-l -c exec env NEXUS_UDP_ADDRESS=100.64.0.7 nexus-server new --client window-0123456789abcdef --next 1" \
    "$(line env NEXUS_UDP_ADDRESS=100.64.0.7 nexus-server new --client window-0123456789abcdef --next 1)"
check "new with a directory" refuse "" "$(line nexus-server new --dir /tmp/elsewhere)"
check "new with a directory after the client" refuse "" \
    "$(line nexus-server new --client window-0123456789abcdef --next 12 --dir /tmp/elsewhere)"
check "history with a directory" refuse "" "$(line nexus-server history-page --dir /tmp/elsewhere 3 1 40)"
check "history with a directory last" refuse "" "$(line nexus-server history-page 3 1 40 --dir /tmp/elsewhere)"
check "history not three numbers" refuse "" "$(line nexus-server history-page 3 1)"
check "history a word not a number" refuse "" "$(line nexus-server history-page 3 1 x)"
check "new with a client and no next" refuse "" "$(line nexus-server new --client window-0123456789abcdef)"
check "new with a next not a number" refuse "" "$(line nexus-server new --client window-0123456789abcdef --next x)"
check "new with an option for a client" refuse "" "$(line nexus-server new --client --dir --next 12)"
check "a nexus variable the link never sets" refuse "" "$(line env NEXUS_HOUSEKEEPING=off nexus-server new)"
check "a service variable" refuse "" "$(line env NEXUS_SERVICE_ENV_PATH=/tmp nexus-server new)"
check "the same variable twice" refuse "" "$(line env NEXUS_ASK_RUNNING=1 NEXUS_ASK_RUNNING=0 nexus-server new)"

# Locales: a phone sends LANG/LC_*, and under bash 3.2 a range like [A-Za-z] or [0-9] admits e-acute, sharp s, raw high
# bytes and fullwidth digits. Each is refused, with each locale the phone may send; plain words still run.
for loc in LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8 LC_ALL=de_DE.UTF-8 LC_ALL=de_DE.ISO8859-1 LC_ALL=fr_FR.UTF-8 LC_COLLATE=en_US.UTF-8 LC_ALL=C; do
    lcheck $loc -- "locale e-acute" refuse "" "$(line nexus-server new "caf$(printf '\303\251')")"
    lcheck $loc -- "locale sharp s" refuse "" "$(line nexus-server new "stra$(printf '\303\237')e")"
    lcheck $loc -- "locale raw high byte" refuse "" "$(line nexus-server new "a$(printf '\303')")"
    lcheck $loc -- "locale latin-1 byte" refuse "" "$(line nexus-server new "a$(printf '\351')")"
    lcheck $loc -- "locale fullwidth digit" refuse "" "$(line nexus-server history-page 3 1 "$(printf '\357\274\221')")"
    lcheck $loc -- "locale digit with e-acute" refuse "" "$(line nexus-server history-page 3 1 "4$(printf '\303\251')")"
    lcheck $loc -- "locale e-acute in a client" refuse "" "$(line nexus-server new --client "w$(printf '\303\251')" --next 1)"
    lcheck $loc -- "locale sharp s in a client" refuse "" "$(line nexus-server new --client "w$(printf '\303\237')" --next 1)"
    lcheck $loc -- "locale raw byte in a client" refuse "" "$(line nexus-server new --client "w$(printf '\303')" --next 1)"
    lcheck $loc -- "locale latin-1 byte in a client" refuse "" "$(line nexus-server new --client "w$(printf '\351')" --next 1)"
    lcheck $loc -- "locale fullwidth in a client" refuse "" "$(line nexus-server new --client "w$(printf '\357\274\221')" --next 1)"
    lcheck $loc -- "locale plain client" run "-l -c exec nexus-server new --client window-0123 --next 7" "$(line nexus-server new --client window-0123 --next 7)"
    lcheck $loc -- "locale plain words" run "-l -c exec nexus-server history-page 3 1 40" "$(line nexus-server history-page 3 1 40)"
done

[ $failures -eq 0 ] || { echo "gate_test: $failures failed"; exit 1; }
echo "gate_test: all passed"
