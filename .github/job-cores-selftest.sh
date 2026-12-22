#!/usr/bin/env bash
# .github/job-cores.sh against its planted cases (tests/ci/job-cores/cases.txt): every repository's share
# (NOVA_JOB_CORES, no argument) as it always was, and nexus's own (NEXUS_JOB_CORES, modes nexus and nexus-tests): unset,
# empty or not a positive integer gives the core count, set gives that many capped at the core count, and nexus never
# reads NOVA_JOB_CORES. Fails when it read no case. Ends with a planted refusal: the same comparison loop, run on a row
# whose expectation is wrong, must fail.
#   bash .github/job-cores-selftest.sh
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
cases="$here/tests/ci/job-cores/cases.txt"
run_case() {  # mode nova nexus nproc -> prints the result
  local mode=$1 nova=$2 nexus=$3 nproc=$4 arg=()
  [ "$mode" = default ] || arg=("$mode")
  local env=(env -u NOVA_JOB_CORES -u NEXUS_JOB_CORES "JOB_CORES_NPROC=$nproc")
  [ "$nova" = - ] || env+=("NOVA_JOB_CORES=${nova//\'\'/}")
  [ "$nexus" = - ] || env+=("NEXUS_JOB_CORES=${nexus//\'\'/}")
  "${env[@]}" sh "$here/.github/job-cores.sh" ${arg[@]+"${arg[@]}"} 2>/dev/null
}
# check_rows FILE: compares every row of FILE with job-cores.sh's answer, one ::error line for each that differs; sets n
# (rows read) and returns 1 when any differed.
check_rows() {
  local mode nova nexus nproc want got status=0
  n=0
  while read -r mode nova nexus nproc want; do
    case "$mode" in '' | '#'*) continue ;; esac
    n=$((n + 1))
    got=$(run_case "$mode" "$nova" "$nexus" "$nproc")
    if [ "$got" != "$want" ]; then
      echo "::error title=job-cores self-test::$mode NOVA_JOB_CORES=$nova NEXUS_JOB_CORES=$nexus on $nproc cores gave '$got', want $want"
      status=1
    fi
  done < "$1"
  return "$status"
}
bad=0 n=0
check_rows "$cases" || bad=1
read_cases=$n
if [ "$read_cases" = 0 ]; then
  echo "::error title=job-cores self-test::read no planted case from $cases"; bad=1
fi
# The planted refusal: the same comparison loop, on one row whose expectation is wrong (NEXUS_JOB_CORES=8 on 64 cores
# is 8, not 64), must fail.
planted=$(mktemp)
trap 'rm -f "$planted"' EXIT
echo "nexus  -  8  64  64" > "$planted"
if check_rows "$planted" > /dev/null; then
  echo "::error title=job-cores self-test::the planted refusal passed: a row wanting 64 for NEXUS_JOB_CORES=8 on 64 cores"; bad=1
elif [ "$n" != 1 ]; then
  echo "::error title=job-cores self-test::the planted refusal read $n rows, not 1"; bad=1
else
  echo "job-cores, planted wrong row (NEXUS_JOB_CORES=8 on 64 cores wanting 64): refused by the comparison loop, as planted"
fi
[ "$bad" = 0 ] && echo "job-cores: all $read_cases planted cases give what they should"
exit "$bad"
