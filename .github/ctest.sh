#!/usr/bin/env bash
# ctest for CI, on Linux, macOS and WSL2 (Windows: ctest.ps1): ctest with the given arguments, where a selection that
# runs no test fails (--no-tests=error) and so does a test that did not run because it was skipped (its
# SKIP_RETURN_CODE) or disabled (DISABLED): no test is ever skipped. ctest lists those under "The following tests did
# not run:" and still exits 0, so this reads its output for that line. A test whose program is missing ("Not Run") is
# already a failure.
#
# Before any test runs, every program the selected tests run must be built: test-targets.txt names each test's targets
# and target-files.txt each target's file (cmake/tiers.cmake writes both at the configure). A selected test whose
# program is not there (a walk a trace check starts through cmake -P, say, which ctest cannot see is missing) fails the
# job here, naming the test and the program. A build directory of a project without cmake/tiers.cmake has no tables,
# and says so.
# tests/ci/ctest-skips plants each case (ctest-selftest.sh).
set -uo pipefail
log=$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/ctest.XXXXXX")
trap 'rm -f "$log"' EXIT

dir=.
args=("$@")
for ((i = 0; i < ${#args[@]}; i++)); do
  case "${args[$i]}" in
    --test-dir) [ $((i + 1)) -lt ${#args[@]} ] && dir=${args[$((i + 1))]} ;;
    --test-dir=*) dir=${args[$i]#--test-dir=} ;;
  esac
done
check_programs() {
  if [ ! -f "$dir/test-targets.txt" ] || [ ! -f "$dir/target-files.txt" ]; then
    # A project of its own (watch/, src/tailscale/) does not include cmake/tiers.cmake: its tests' programs are their
    # commands, which ctest reports "Not Run" when missing.
    echo "ctest.sh: $dir has no test-targets.txt and target-files.txt (a project without cmake/tiers.cmake), so the programs its tests run are not checked before the run; a missing command fails as ctest's Not Run"
    return 0
  fi
  selected=$(ctest "$@" -N 2>/dev/null | sed -n 's/^ *Test *#[0-9]*: //p')
  missing=$(printf '%s\n' "$selected" | awk -v targets="$dir/test-targets.txt" -v files="$dir/target-files.txt" '
    BEGIN {
      while ((getline line < targets) > 0) { n = split(line, f, " "); need[f[1]] = ""; for (i = 2; i <= n; i++) need[f[1]] = need[f[1]] " " f[i] }
      while ((getline line < files) > 0) { split(line, f, " "); file[f[1]] = substr(line, length(f[1]) + 2) }
    }
    $0 == "" { next }
    !($0 in need) { print "MISS\t" $0 "\tis in no line of test-targets.txt (registered outside cmake/test_targets.cmake)"; next }
    {
      n = split(need[$0], t, " ")
      for (i = 1; i <= n; i++) {
        if (!(t[i] in file)) { print "MISS\t" $0 "\truns " t[i] ", which is in no line of target-files.txt"; continue }
        if (file[t[i]] == "-") continue
        print "CHECK\t" $0 "\t" t[i] "\t" file[t[i]]
      }
    }')
  bad=""
  while IFS=$'\t' read -r kind test what path; do
    case "$kind" in
      CHECK) [ -e "$path" ] || bad="$bad"$'\n'"  $test runs $what, and $path was not built" ;;
      MISS) bad="$bad"$'\n'"  $test $what" ;;
    esac
  done <<< "$missing"
  if [ -n "$bad" ]; then
    echo "::error title=A program is missing::the selected tests run programs this build directory lacks, so they would fail without running: build them first (bash .github/build-tests.sh $dir <the same selection>)"
    printf '%s\n' "${bad#$'\n'}"
    return 1
  fi
}
check_programs "$@" || exit 1

ctest "$@" --no-tests=error 2>&1 | tee "$log"
rc=${PIPESTATUS[0]}
if grep -q '^The following tests did not run:' "$log"; then
  echo "::error title=A test did not run::a test was skipped or disabled, and no test is ever skipped: make it run, or move it to the tier that can run it"
  sed -n '/^The following tests did not run:/,/^$/p' "$log"
  exit 1
fi
exit "$rc"
