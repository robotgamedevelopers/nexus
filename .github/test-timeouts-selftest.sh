#!/usr/bin/env bash
# cmake/no_test_timeouts.cmake against its planted cases (tests/ci/test-timeouts), configured both ways: with
# NEXUS_TLC_UNCAPPED=ON (the nightly) every test has TIMEOUT 0, the ones with their own cap, the one in a subdirectory
# and the one with none; without it the caps stay (2 and 120) and the test with none still has none. Exits 1 if any case
# comes out otherwise. Run from the repository's root.
set -uo pipefail
here=$(pwd)
work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/test-timeouts.XXXXXX")
trap 'rm -rf "$work"' EXIT
bad=0
# <test>=<TIMEOUT or none> for every test, from the CTestTestfile.cmake files the configure wrote
timeouts() {
  find "$1" -name CTestTestfile.cmake -exec cat {} + |
    sed -n -E 's/^set_tests_properties\(("|\[=\[)?([A-Za-z_]+)("|\]=\])? PROPERTIES .*TIMEOUT "([0-9]+)".*/\2=\4/p' | sort | tr '\n' ' '
}
for mode in ON OFF; do
  if ! cmake -S "$here/tests/ci/test-timeouts" -B "$work/$mode" "-DNEXUS_TLC_UNCAPPED=$mode" > "$work/out" 2>&1; then
    echo "::error title=no_test_timeouts.cmake self-test::the planted configure with NEXUS_TLC_UNCAPPED=$mode failed"
    cat "$work/out"; bad=1; continue
  fi
  got=$(timeouts "$work/$mode")
  if [ "$mode" = ON ]; then
    want="capped=0 capped_in_sub=0 uncapped_by_name=0 "
  else
    want="capped=2 capped_in_sub=120 "
  fi
  if [ "$got" = "$want" ]; then
    echo "no_test_timeouts.cmake, NEXUS_TLC_UNCAPPED=$mode: ${got}as planted"
  else
    echo "::error title=no_test_timeouts.cmake self-test::NEXUS_TLC_UNCAPPED=$mode gave '$got', not '$want'"
    find "$work/$mode" -name CTestTestfile.cmake -exec cat {} +
    bad=1
  fi
done
exit "$bad"
