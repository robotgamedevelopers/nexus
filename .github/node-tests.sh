#!/usr/bin/env bash
# node --test for CI, as .github/go-tests.sh is go test's: runs a command that runs `node --test` (in the current
# directory) and fails on a failed test, on any skipped or todo test (no test is ever skipped: a test that cannot run
# here belongs to a job that can run it, or the job gives it what it needs) and on a run of no tests at all. Reads the
# run's own summary, in the tap reporter's form (`# tests 3`) or the spec reporter's (`ℹ tests 3`).
#
#   bash .github/node-tests.sh <command...>      e.g. (in drivers/claude) bash ../../.github/node-tests.sh npm test
#
# Planted cases: tests/ci/node-skips (bash .github/node-tests.sh --selftest, from the repository's root).
set -uo pipefail

count() { # the summary's count for $1 (0 when absent), from the log $2
  local n
  n=$(grep -E "^(# |ℹ )$1 [0-9]+$" "$2" | tail -1 | grep -oE '[0-9]+$')
  echo "${n:-0}"
}

run() {
  local log rc tests pass fail skipped todo empty
  log=$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/node-tests.XXXXXX")
  trap 'rm -f "${log:-}"' RETURN
  "$@" > "$log" 2>&1
  rc=$?
  cat "$log"
  tests=$(count tests "$log"); pass=$(count pass "$log"); fail=$(count fail "$log")
  skipped=$(count skipped "$log"); [ "$skipped" -eq 0 ] && skipped=$(count skip "$log")
  todo=$(count todo "$log")
  empty=$(grep -cE '^\s*(ok [0-9]+ - |✔ ).*\.[cm]?js( \([0-9.]+ms\))?$' "$log")
  grep -E '# SKIP|# TODO|^\s*﹣ ' "$log" | sed 's/^/skipped: /'
  rm -f "$log"
  echo "node tests: $tests tests, $pass passed, $fail failed, $skipped skipped, $todo todo"
  if [ "$rc" -ne 0 ] || [ "$fail" -ne 0 ]; then
    echo "::error title=node test failed::$* exited $rc, $fail failed"; return 1
  fi
  if [ "$skipped" -ne 0 ] || [ "$todo" -ne 0 ]; then
    echo "::error title=A node test was skipped::$skipped skipped, $todo todo, and no test is ever skipped: make it run here, or move it to a job that can run it"
    return 1
  fi
  # A test file that defines no test is reported as one passing test named for the file: a run of nothing.
  if [ "$empty" -ne 0 ]; then
    echo "::error title=A test file ran no test::$empty test file(s) defined no test"; return 1
  fi
  if [ "$tests" -eq 0 ] || [ "$pass" -eq 0 ]; then
    echo "::error title=No node test ran::$* ran no test (or printed no summary)"; return 1
  fi
  return 0
}

if [ "${1-}" = --selftest ]; then
  bad=0
  planted=tests/ci/node-skips
  for reporter in tap spec; do
    if out=$(run node --test --test-reporter="$reporter" "$planted/pass/*.test.js" 2>&1); then echo "node-tests, pass ($reporter): passes, as planted"; else echo "::error::node-tests self-test: the pass case failed ($reporter)"; echo "$out"; bad=1; fi
    for case in skip fail none; do
      if out=$(run node --test --test-reporter="$reporter" "$planted/$case/*.test.js" 2>&1); then
        echo "::error::node-tests self-test: the $case case passed ($reporter); it should fail"; echo "$out"; bad=1
      else
        echo "node-tests, $case ($reporter): fails, as planted"
      fi
    done
  done
  exit "$bad"
fi
run "$@"
