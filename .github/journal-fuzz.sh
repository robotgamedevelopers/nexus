#!/usr/bin/env bash
# A run of the journal's fuzz target (tests/store/journal_fuzz.cpp, docs/ci-tiers.md, "Sanitizers and fuzzing") in a build directory configured
# with NEXUS_FUZZ=ON (nexus-build's linux-asan): writes the seed corpus (journal_fuzz_seeds, from a real store's
# records), then fuzzes for <runs> inputs from it and from <corpus-dir> (kept between runs where the caller keeps it).
#
#   bash .github/journal-fuzz.sh <build-dir> <corpus-dir> <artifacts-dir> <runs> [seed]
#
# ci.yml's journal-fuzz job gives 10000 runs with seed 1 (the same inputs every time, so a pull request's
# result is its code's); the nightly's gives 3 million with no seed (a new one each night), on a corpus it keeps. The run
# is counted in inputs, never in time. Any crash, sanitizer report, leak or broken check (journal_fuzz says which)
# fails it, with the input that did it written to <artifacts-dir> and printed in base64 to reproduce:
#   <build-dir>/tests/store/journal_fuzz <artifacts-dir>/crash-...
set -euo pipefail
dir=$1
corpus=$2
artifacts=$3
runs=$4
seed=${5:-0}
fuzz="$dir/tests/store/journal_fuzz"
seeds_program="$dir/tests/store/journal_fuzz_seeds"
for p in "$fuzz" "$seeds_program"; do
  [ -x "$p" ] || { echo "::error::no $p: configure $dir with -DNEXUS_FUZZ=ON and build journal_fuzz journal_fuzz_seeds"; exit 1; }
done
case "$runs" in ''|*[!0-9]*|0) echo "::error::runs is '$runs', not a count above 0"; exit 1 ;; esac
seeds=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/journal-seeds.XXXXXX")
trap 'rm -rf "$seeds"' EXIT
"$seeds_program" "$seeds"
mkdir -p "$corpus" "$artifacts"
log="$artifacts/journal_fuzz.log"
start=$(date +%s)
rc=0
"$fuzz" -seed="$seed" -runs="$runs" -print_final_stats=1 -artifact_prefix="$artifacts/" "$corpus" "$seeds" \
  > "$log" 2>&1 || rc=$?
secs=$(( $(date +%s) - start ))
tail -n 40 "$log"
done_runs=$(sed -n 's/^stat::number_of_executed_units: *//p' "$log" | tail -1)
if [ "$rc" -ne 0 ]; then
  echo "::error title=journal_fuzz::journal_fuzz exit $rc after ${secs} s: the input that did it is in $artifacts (above, in base64)"
  exit "$rc"
fi
if [ -z "$done_runs" ] || [ "$done_runs" -lt "$runs" ]; then
  echo "::error::journal_fuzz ended with ${done_runs:-no} inputs run of $runs"
  exit 1
fi
echo "journal_fuzz: $done_runs inputs in ${secs} s, corpus $(find "$corpus" -type f | wc -l | tr -d ' ') files, nothing found"
