#!/usr/bin/env bash
# Run with the pinned TLC jar on the nightly runner. Keep all TLC output
# (including counterexample modules) outside the checkout.
set -euo pipefail
jar=${1:-${TLA2TOOLS_JAR:?provide the pinned tla2tools.jar}}
[[ $jar = /* ]] || jar="$PWD/$jar"
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
cd "$(dirname "$0")"
cp Nightly.tla NightlyTrace.tla Nightly.cfg "$work/"
cd "$work"

check() {
    local fault=$1 expected=$2 rc=0
    sed "s/Fault = \"none\"/Fault = \"$fault\"/" Nightly.cfg > Check.cfg
    java -XX:+UseParallelGC -Xmx256m -cp "$jar" tlc2.TLC -workers 1 -config Check.cfg Nightly > result 2>&1 || rc=$?
    if [[ $fault = none ]]; then
        if [[ $rc = 0 ]] && grep -Fq 'Model checking completed. No error has been found.' result; then
            grep 'distinct states found' result
            return
        fi
    elif [[ $rc = 12 ]] && grep -Fq "Invariant $expected is violated." result; then
        echo "Witness $fault violated $expected as expected"
        return
    fi
    cat result >&2
    echo "Nightly $fault expected $expected, TLC exited $rc" >&2
    exit 1
}

check none pass
check reverse Ordered
check late Inside
check queued Cutoff
check running Cutoff
check rent NoRental
