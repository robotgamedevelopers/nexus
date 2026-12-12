#!/usr/bin/env bash
# Refuses a time limit anywhere in the nightly (Glenn, 2026-11-21 and 2026-11-30: "nightly builds HAVE NO TIME LIMIT";
# the only time limit anywhere is the 2 minutes of a pull request's unit and functional CI).
#
# In ROOT/.github/workflows/nightly.yml and nightly-wide.yml:
#   - every job that runs steps has `timeout-minutes: 7200` (5 days, the most GitHub allows a self-hosted runner's job;
#     leaving it out means GitHub's default of 360 minutes, which is a limit);
#   - no step has `timeout-minutes`, and no run line wraps a command in `timeout`/`gtimeout` or gives ctest
#     `--timeout`, `--test-timeout` or CTEST_TEST_TIMEOUT;
#   - every `cmake -S` configure has -DNEXUS_TLC_UNCAPPED=ON (CMakeLists.txt: no TLC cap and no ctest TIMEOUT on a
#     model check), and every step that uses the nexus-build or windows-build action gives it `tlc-uncapped: "ON"`;
#   - CMakeLists.txt includes cmake/no_test_timeouts.cmake, which under NEXUS_TLC_UNCAPPED=ON sets every test's TIMEOUT to
#     0 (the per-test caps of the per-pull-request unit and functional tests stay in their definitions; a nightly test
#     has none; .github/test-timeouts-selftest.sh plants both configures);
#   - a job that calls a workflow (`uses: ./.github/workflows/X.yml`) passes `prime: true`, and in X every
#     `timeout-minutes` is exactly `${{ inputs.prime && 7200 || 2 }}`: 7200 for the nightly's call, and the 2 minutes
#     of a pull request's call (ci.yml, prime false) untouched; and every `cmake -S .` configure in X passes
#     "-DNEXUS_TLC_UNCAPPED=$UNCAPPED" with UNCAPPED: ${{ inputs.prime && 'ON' || 'OFF' }}.
# Nothing here reads or changes a per-pull-request workflow's own limits.
#
#   bash .github/nightly-no-limit-check.sh [ROOT]   checks ROOT (defaults to .); exits 1 on a refusal
#   bash .github/nightly-no-limit-check.sh --selftest   runs it against its planted cases (tests/ci/nightly-no-limit):
#                                                       good passes, and every other case fails with its own message
set -uo pipefail

check() {
  local root=$1 workflow=${2:-nightly.yml} out called name
  local f="$root/.github/workflows/$workflow"
  if [ ! -f "$f" ]; then echo "::error::no $f"; return 1; fi
  out=$(awk -v file=".github/workflows/$workflow" '
    function err(line, msg) { printf "::error file=%s,line=%d::%s\n", file, line, msg; bad = 1 }
    function endstep() {
      if (step_uses ~ /\.github\/actions\/(nexus-build|windows-build)/ && !step_ok)
        err(step_line, "this step uses " step_uses " without `tlc-uncapped: \"ON\"`: the nightly configures with NEXUS_TLC_UNCAPPED=ON, so no TLC check has a cap")
      step_uses = ""; step_ok = 0
    }
    function endjob() {
      endstep()
      if (job != "" && !job_uses && job_timeout != "7200")
        err(job_line, "job " job " has " (job_timeout == "" ? "no timeout-minutes" : "timeout-minutes: " job_timeout) ": every nightly job has timeout-minutes: 7200, the most a self-hosted runner allows; a nightly has no time limit")
      if (job_uses && !job_prime)
        err(job_line, "job " job " calls " job_uses " without `prime: true`: the nightly calls it with its time limit off")
      job = ""
    }
    function flush_cmake(    c) {
      if (cmd == "") return
      if (cmd ~ /cmake -S/ && cmd !~ /-DNEXUS_TLC_UNCAPPED=ON/)
        err(cmd_line, "this configure lacks -DNEXUS_TLC_UNCAPPED=ON: the nightly has no TLC cap and no ctest TIMEOUT")
      cmd = ""
    }
    BEGIN { bad = 0; injobs = 0; job = ""; cmd = "" }
    /^jobs:/ { injobs = 1; next }
    {
      line = $0
      if (line ~ /^[[:space:]]*#/) next
      # logical command lines: a trailing backslash or backtick continues the line
      if (cmd == "") cmd_line = NR
      piece = line; sub(/[[:space:]]*$/, "", piece)
      if (piece ~ /[\\`]$/) { sub(/[\\`]$/, "", piece); cmd = cmd " " piece; }
      else { cmd = cmd " " piece; flush_cmake() }
      if (line ~ /(^|[^A-Za-z_-])(g?timeout)[[:space:]]+-?[0-9A-Za-z$]/ && line !~ /timeout-minutes/)
        err(NR, "a `timeout` wrapper: a nightly command has no time limit")
      if (line ~ /--timeout|--test-timeout|CTEST_TEST_TIMEOUT/)
        err(NR, "a ctest timeout: a nightly test has no time limit")
      if (!injobs) next
      if (line ~ /^  [A-Za-z0-9_-]+:[[:space:]]*$/) {
        endjob()
        job = line; sub(/^  /, "", job); sub(/:.*$/, "", job)
        job_line = NR; job_timeout = ""; job_uses = ""; job_prime = 0
        next
      }
      if (line ~ /^    timeout-minutes:/) {
        job_timeout = line; sub(/^    timeout-minutes:[[:space:]]*/, "", job_timeout); sub(/[[:space:]]+#.*$/, "", job_timeout)
        sub(/[[:space:]]+$/, "", job_timeout)
        next
      }
      if (line ~ /^[[:space:]]+timeout-minutes:/) { err(NR, "a step has timeout-minutes: a nightly step has no time limit"); next }
      if (line ~ /^    uses:/) { job_uses = line; sub(/^    uses:[[:space:]]*/, "", job_uses); next }
      if (line ~ /^      prime:[[:space:]]*true[[:space:]]*$/) job_prime = 1
      if (line ~ /^      - /) { endstep(); step_line = NR }
      if (line ~ /^(      - |        )uses:/) { step_uses = line; sub(/^.*uses:[[:space:]]*/, "", step_uses) }
      if (line ~ /^          tlc-uncapped:[[:space:]]*"ON"[[:space:]]*$/) step_ok = 1
    }
    END { flush_cmake(); endjob(); exit bad }
  ' "$f" 2>&1)
  local rc=$?
  if ! grep -qE '^include\(cmake/no_test_timeouts\.cmake\)' "$root/CMakeLists.txt" 2>/dev/null; then
    echo "::error file=CMakeLists.txt::it does not include(cmake/no_test_timeouts.cmake): with NEXUS_TLC_UNCAPPED=ON every test's TIMEOUT must be 0, or a slow nightly runner fails a test on its per-pull-request cap"
    rc=1
  fi
  if [ -n "$out" ]; then printf '%s\n' "$out"; fi
  # the workflows nightly.yml calls: only their `prime` branch is the nightly's
  while IFS= read -r name; do
    called="$root/.github/workflows/$name"
    if [ ! -f "$called" ]; then echo "::error file=.github/workflows/$workflow::calls ./.github/workflows/$name, which does not exist"; rc=1; continue; fi
    while IFS=: read -r line text; do
      if ! printf '%s' "$text" | grep -qE '^[[:space:]]*timeout-minutes:[[:space:]]*\$\{\{ inputs\.prime && 7200 \|\| 2 \}\}[[:space:]]*$'; then
        echo "::error file=.github/workflows/$name,line=$line::$text: a job the nightly calls has timeout-minutes \${{ inputs.prime && 7200 || 2 }}: 7200 when the nightly primes, the 2 minutes of a pull request's call otherwise"
        rc=1
      fi
    done < <(grep -n 'timeout-minutes:' "$called")
    # A configure of nexus (`cmake -S .`) in a called workflow takes NEXUS_TLC_UNCAPPED from prime: ON for the nightly.
    if ! awk '
        /^[[:space:]]*UNCAPPED: \$\{\{ inputs\.prime && .ON. \|\| .OFF. \}\}[[:space:]]*$/ { env = 1 }
        /cmake -S \. / { cmd = $0; while (cmd ~ /\\[[:space:]]*$/ && (getline more) > 0) cmd = cmd more
                         n++; if (index(cmd, "-DNEXUS_TLC_UNCAPPED=$UNCAPPED") == 0) bad = 1 }
        END { exit (n > 0 && (bad || !env)) ? 1 : 0 }' "$called"; then
      echo "::error file=.github/workflows/$name::a configure here lacks \"-DNEXUS_TLC_UNCAPPED=\$UNCAPPED\" with UNCAPPED: \${{ inputs.prime && 'ON' || 'OFF' }}: the nightly's call has no TLC cap and no ctest TIMEOUT"
      rc=1
    fi
    if ! grep -q 'timeout-minutes:' "$called"; then
      echo "::error file=.github/workflows/$name::no timeout-minutes at all: its jobs would have GitHub's default of 360 minutes in the nightly"
      rc=1
    fi
  done < <(sed -n 's#^[[:space:]]*uses:[[:space:]]*\./\.github/workflows/\([^[:space:]@]*\).*#\1#p' "$f" | sort -u)
  if [ "$rc" = 0 ]; then
    echo "$workflow has no time limit: $(grep -c '^    timeout-minutes: 7200$' "$f") job(s) at 7200 minutes, no step timeout, no timeout wrapper, every configure with NEXUS_TLC_UNCAPPED=ON, and no per-test TIMEOUT under it"
  fi
  return "$rc"
}

check_both() {
  local failed=0
  check "$1" nightly.yml || failed=1
  check "$1" nightly-wide.yml || failed=1
  return "$failed"
}

if [ "${1-}" = --selftest ]; then
  bad=0
  planted=tests/ci/nightly-no-limit
  if out=$(check "$planted/good" 2>&1); then
    echo "nightly-no-limit-check, good: passes, as planted"
  else
    echo "::error title=nightly-no-limit-check self-test::the good case failed"; echo "$out"; bad=1
  fi
  # case: the message its refusal must carry
  while IFS='|' read -r case want; do
    if out=$(check "$planted/$case" 2>&1); then
      echo "::error title=nightly-no-limit-check self-test::the $case case passed; it should fail"; echo "$out"; bad=1
    elif ! printf '%s\n' "$out" | grep -qF -- "$want"; then
      echo "::error title=nightly-no-limit-check self-test::the $case case failed for another reason than '$want'"; echo "$out"; bad=1
    else
      echo "nightly-no-limit-check, $case: refused, as planted ($want)"
    fi
  done <<'CASES'
job-no-timeout|no timeout-minutes
job-short-timeout|timeout-minutes: 360
step-timeout|a step has timeout-minutes
timeout-wrapper|a `timeout` wrapper
ctest-timeout|a ctest timeout
configure-capped|lacks -DNEXUS_TLC_UNCAPPED=ON
action-capped|without `tlc-uncapped: "ON"`
called-no-prime|without `prime: true`
called-short|inputs.prime && 7200 || 2
called-capped|a configure here lacks
cmake-keeps-timeouts|does not include(cmake/no_test_timeouts.cmake)
CASES
  # Both jobs have a short limit. The daily error must not hide the weekly error.
  if out=$(check_both "$planted/job-short-timeout" 2>&1) ||
      [[ "$out" != *"file=.github/workflows/nightly.yml,"*"timeout-minutes: 360"* ||
         "$out" != *"file=.github/workflows/nightly-wide.yml,"*"timeout-minutes: 120"* ]]; then
    echo "::error title=nightly-no-limit-check self-test::expected both short job limits"; echo "$out"; bad=1
  else
    echo "nightly-no-limit-check, both workflows reported their short limits"
  fi
  exit "$bad"
fi
check_both "${1:-.}"
