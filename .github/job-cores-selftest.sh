#!/usr/bin/env bash
# .github/job-cores.sh against its planted cases (tests/ci/job-cores/cases.txt): every repository's share
# (NOVA_JOB_CORES, no argument) as it always was, and nexus's own (NEXUS_JOB_CORES, modes nexus and nexus-tests): unset,
# empty or not a positive integer gives the core count, set gives that many capped at the core count, and nexus never
# reads NOVA_JOB_CORES. Ends with a planted refusal: a case whose expectation is wrong must fail here.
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
bad=0 n=0
while read -r mode nova nexus nproc want; do
  case "$mode" in '' | '#'*) continue ;; esac
  n=$((n + 1))
  got=$(run_case "$mode" "$nova" "$nexus" "$nproc")
  if [ "$got" != "$want" ]; then
    echo "::error title=job-cores self-test::$mode NOVA_JOB_CORES=$nova NEXUS_JOB_CORES=$nexus on $nproc cores gave '$got', want $want"
    bad=1
  fi
done < "$cases"
# The planted refusal: the check itself must see a wrong answer.
if [ "$(run_case nexus - 8 64)" = 64 ]; then
  echo "::error title=job-cores self-test::the planted refusal passed: NEXUS_JOB_CORES=8 on 64 cores gave 64"; bad=1
else
  echo "job-cores, planted wrong expectation (NEXUS_JOB_CORES=8 on 64 cores is not 64): refused, as planted"
fi
[ "$bad" = 0 ] && echo "job-cores: all $n planted cases give what they should"
exit "$bad"
