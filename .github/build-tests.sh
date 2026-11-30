#!/usr/bin/env bash
# Builds what a selection of tests runs, and nothing else: the CI jobs that run a selection other than a tier (each
# model shard) build from it, so a shard can never miss a program its tests start (cmake/tiers.cmake writes
# test-targets.txt, every test with the targets it runs, at the end of the configure).
#
#   bash .github/build-tests.sh <build-dir> <ctest selection...>   e.g. -L '^model$' -R '^tlc_link_' -E '^tlc_link_tabs$'
#
# Builds with $JOBS parallel jobs (all cores when unset). Fails when the selection names no test, when a selected test
# has no line in test-targets.txt (a configure from before it, or a test registered outside the wrapper), or when the
# build fails; a selection whose tests run no program of this build builds nothing and says so. Runs under macOS's
# bash 3.2 too.
set -euo pipefail
dir=$1
shift
table="$dir/test-targets.txt"
if [ ! -f "$table" ]; then
  echo "::error::no $table: configure $dir first (cmake/tiers.cmake writes it)"
  exit 1
fi
selected=$(ctest --test-dir "$dir" -N "$@" | sed -n 's/^ *Test *#[0-9]*: //p')
if [ -z "$selected" ]; then
  echo "::error::the selection ($*) names no test in $dir"
  exit 1
fi
count=$(printf '%s\n' "$selected" | wc -l | tr -d ' ')
# Each selected test's targets; a test with no line in the table is printed as "MISSING <test>".
found=$(printf '%s\n' "$selected" | awk 'NR == FNR { line[$1] = $0; next }
  !($1 in line) { print "MISSING " $1; next }
  { n = split(line[$1], f, " "); for (i = 2; i <= n; i++) print f[i] }' "$table" -)
missing=$(printf '%s\n' "$found" | sed -n 's/^MISSING //p')
if [ -n "$missing" ]; then
  echo "::error::no line in $table for: $(echo $missing): cmake/tiers.cmake did not see them"
  exit 1
fi
targets=$(printf '%s\n' "$found" | sed '/^$/d' | sort -u | tr '\n' ' ')
if [ -z "${targets// /}" ]; then
  echo "$count tests selected; they run no program of this build, so nothing is built"
  exit 0
fi
echo "$count tests selected; building what they run: $targets"
# shellcheck disable=SC2086 # one word per target
cmake --build "$dir" --parallel "${JOBS:-$(getconf _NPROCESSORS_ONLN)}" --target $targets
