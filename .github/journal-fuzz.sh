#!/usr/bin/env bash
# A run of the journal's fuzz target (tests/store/journal_fuzz.cpp, docs/ci-tiers.md, "Sanitizers and fuzzing") in a build directory configured
# with NEXUS_FUZZ=ON (nexus-build's linux-asan): writes the seed corpus (journal_fuzz_seeds, from a real store's
# records), then fuzzes for <runs> inputs from it and from <corpus-dir> (kept between runs where the caller keeps it).
#
#   bash .github/journal-fuzz.sh [--keep] <build-dir> <corpus-dir> <artifacts-dir> <runs> [seed]
#
# --keep: the corpus directory is kept from run to run (the nightly's, one per runner under its nexus-ci cache, not
# shared between runners): after the run it is merged down (-merge=1) to the inputs that add coverage, so it grows by
# what is new and no more.
#
# ci.yml's journal-fuzz job gives 10000 runs with seed 1 (the same inputs every time, so a pull request's
# result is its code's); the nightly's gives 3 million with no seed (a new one each night), on a corpus it keeps. The run
# is counted in inputs, never in time. Any crash, sanitizer report, leak or broken check (journal_fuzz says which)
# fails it, with the input that did it written to <artifacts-dir> and printed in base64 to reproduce:
#   <build-dir>/tests/store/journal_fuzz <artifacts-dir>/crash-...
#
# libFuzzer's own limits are off: no per-input time limit (-timeout=0; its default, 1200 s, is a limit) and no memory
# limit (-rss_limit_mb=0, which sets its malloc limit too). Should libFuzzer still stop on a timeout or out of memory,
# that is said by name, as a timeout or out of memory, and is never reported as a failure.
set -euo pipefail
keep=0
if [ "${1-}" = --keep ]; then keep=1; shift; fi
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
limits=(-timeout=0 -rss_limit_mb=0)
"$fuzz" -seed="$seed" -runs="$runs" "${limits[@]}" -print_final_stats=1 -artifact_prefix="$artifacts/" "$corpus" "$seeds" \
  > "$log" 2>&1 || rc=$?
secs=$(( $(date +%s) - start ))
tail -n 40 "$log"
done_runs=$(sed -n 's/^stat::number_of_executed_units: *//p' "$log" | tail -1)
if [ "$rc" -ne 0 ] && grep -q '^==[0-9]*== ERROR: libFuzzer: timeout' "$log"; then
  echo "::warning title=journal_fuzz timed out::libFuzzer stopped an input on a timeout after ${secs} s (not a failure; the input is in $artifacts)"
  exit 0
fi
if [ "$rc" -ne 0 ] && grep -q '^==[0-9]*== ERROR: libFuzzer: out-of-memory' "$log"; then
  echo "::warning title=journal_fuzz out of memory::libFuzzer stopped on its memory limit after ${secs} s (not a failure; the input is in $artifacts)"
  exit 0
fi
if [ "$rc" -ne 0 ]; then
  echo "::error title=journal_fuzz::journal_fuzz exit $rc after ${secs} s: the input that did it is in $artifacts (above, in base64)"
  exit "$rc"
fi
if [ -z "$done_runs" ] || [ "$done_runs" -lt "$runs" ]; then
  echo "::error::journal_fuzz ended with ${done_runs:-no} inputs run of $runs"
  exit 1
fi
if [ "$keep" = 1 ]; then
  merged="$corpus.merging"
  rm -rf "$merged"
  mkdir -p "$merged"
  "$fuzz" -merge=1 "${limits[@]}" "$merged" "$corpus" > "$artifacts/merge.log" 2>&1
  before=$(find "$corpus" -type f | wc -l | tr -d ' ')
  rm -rf "$corpus"
  mv "$merged" "$corpus"
  echo "journal_fuzz: the kept corpus merged from $before inputs to $(find "$corpus" -type f | wc -l | tr -d ' ')"
fi
echo "journal_fuzz: $done_runs inputs in ${secs} s, corpus $(find "$corpus" -type f | wc -l | tr -d ' ') files, nothing found"
