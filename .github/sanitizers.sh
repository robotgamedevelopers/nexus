#!/usr/bin/env bash
# Every test program under AddressSanitizer and UndefinedBehaviorSanitizer (nightly.yml's sanitizers-linux): in a
# build directory configured with the sanitizers (nexus-build's linux-asan), builds and runs every test that runs a
# program of that build, and fails on any sanitizer report, as well as on any test that fails.
#
#   bash .github/sanitizers.sh <build-dir> <reports-dir> [ctest arguments...]   e.g. -j "$TEST_JOBS"
#   bash .github/sanitizers.sh --list <build-dir>   prints the tests it would run, one a line, and builds nothing
#
# The tests are never listed by hand: they are the lines of test-targets.txt that name a target (cmake/tiers.cmake
# writes it at the configure, every test of the build with the targets it runs), so a test program added anywhere in
# CMake is run here the night it lands. A test that runs no program of this build (a TLC spec on its own, a Python
# check) has nothing for a sanitizer to see and is left to its own job. The programs are built with
# .github/build-tests.sh from the same list, and run through .github/ctest.sh, which fails a run of no tests and a
# skipped test.
#
# A report fails the run even when the program that made it was a child whose exit status a test does not look at:
# ASan, LeakSanitizer and UBSan write each report to a file of its own under <reports-dir> (log_path), and every one
# found there after the run is printed and fails it. halt_on_error stops a program at its first report; the build's
# -fno-sanitize-recover=all makes every UBSan check fatal.
set -euo pipefail
if [ "${1-}" = --list ]; then
  dir=$2
  table="$dir/test-targets.txt"
  [ -f "$table" ] || { echo "::error::no $table: configure $dir first (cmake/tiers.cmake writes it)"; exit 1; }
  awk 'NF > 1 { print $1 }' "$table"
  exit 0
fi
dir=$1
reports=$2
shift 2
table="$dir/test-targets.txt"
if [ ! -f "$table" ]; then
  echo "::error::no $table: configure $dir first (cmake/tiers.cmake writes it)"
  exit 1
fi
if ! grep -q -- '-fsanitize=address,undefined' "$dir/CMakeCache.txt"; then
  echo "::error::$dir is not built with -fsanitize=address,undefined (nexus-build's linux-asan configures it)"
  exit 1
fi
rm -rf "$reports"
mkdir -p "$reports"
reports=$(cd "$reports" && pwd -P)
list="$reports/tests.txt"
awk 'NF > 1 { print $1 }' "$table" > "$list"
count=$(wc -l < "$list" | tr -d ' ')
if [ "$count" -eq 0 ]; then
  echo "::error::$table names no test that runs a program of this build: nothing would run"
  exit 1
fi
programs=$(bash .github/build-tests.sh --list "$dir" --tests-from-file "$list" | wc -l | tr -d ' ')
echo "sanitizers: $count tests run $programs programs of $dir (test-targets.txt)"

start=$(date +%s)
bash .github/build-tests.sh "$dir" --tests-from-file "$list"
echo "sanitizers: built in $(( $(date +%s) - start )) s"

start=$(date +%s)
rc=0
ASAN_OPTIONS="halt_on_error=1:detect_leaks=1:log_path=$reports/asan" \
LSAN_OPTIONS="log_path=$reports/lsan" \
UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1:log_path=$reports/ubsan" \
  bash .github/ctest.sh --test-dir "$dir" --tests-from-file "$list" --output-on-failure "$@" || rc=$?
echo "sanitizers: $count tests ran in $(( $(date +%s) - start )) s, ctest exit $rc"

found=$(find "$reports" -type f \( -name 'asan.*' -o -name 'lsan.*' -o -name 'ubsan.*' \) | sort)
if [ -n "$found" ]; then
  n=$(printf '%s\n' "$found" | wc -l | tr -d ' ')
  echo "::error title=Sanitizer reports::$n sanitizer report(s), each below"
  while IFS= read -r f; do
    echo "---- $f"
    cat "$f"
  done <<< "$found"
  exit 1
fi
echo "sanitizers: no sanitizer report"
exit "$rc"
