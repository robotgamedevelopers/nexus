#!/usr/bin/env bash
# go test for CI, as .github/ctest.sh is ctest's: runs `go test -json -count=1 <args>` in a module's directory and
# fails on a failed test, on any skipped test (no test is ever skipped: a test that cannot run here belongs to a job
# that can run it) and on a run of no tests at all. Prints each package's result and the counts.
#
#   bash .github/go-tests.sh <module-dir> [go test arguments...]   e.g. tools/secrets -tags functional ./...
#
# Go is the runner machine's (on the PATH or ~/sdk/bin/go), with GOTOOLCHAIN=local. Planted cases:
# tests/ci/go-skips (bash .github/go-tests.sh --selftest).
set -uo pipefail

run() {
  local dir=$1
  shift
  local go log rc passed failed skipped
  go=$(command -v go || echo "$HOME/sdk/bin/go")
  log=$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/go-tests.XXXXXX")
  (cd "$dir" && GOTOOLCHAIN=local "$go" test -json -count=1 "$@") > "$log" 2>&1
  rc=$?
  # Each test's own result lines (they carry "Test"); a package's lines do not.
  passed=$(grep -c '"Action":"pass".*"Test":' "$log")
  failed=$(grep -c '"Action":"fail".*"Test":' "$log")
  skipped=$(grep -c '"Action":"skip".*"Test":' "$log")
  grep -E '"Action":"(pass|fail|skip)"' "$log" | grep -v '"Test":' | sed -E 's/.*"Action":"([a-z]+)".*"Package":"([^"]*)".*/\2: \1/'
  grep '"Action":"skip".*"Test":' "$log" | sed -E 's/.*"Test":"([^"]*)".*/skipped: \1/'
  # A test that could not run a part here says so with a NOT RUN line (it is never a skip): each is reported.
  local notrun
  notrun=$(grep -o '"Output":"[^"]*NOT RUN: [^"]*' "$log" | sed -E 's/.*NOT RUN: //; s/\\n$//' | sort -u)
  if [ -n "$notrun" ]; then
    while IFS= read -r line; do echo "::warning title=Not run here::$dir: $line"; done <<< "$notrun"
  fi
  echo "$dir: $passed passed, $failed failed, $skipped skipped"
  if [ "$rc" -ne 0 ] || [ "$failed" -ne 0 ]; then
    grep -v '^{' "$log" | head -50
    grep -E '"Action":"(build-)?output"' "$log" | sed -E 's/.*"Output":"(.*)"}$/\1/' | sed 's/\\n$//; s/\\t/\t/g; s/\\"/"/g' | tail -80
    echo "::error title=go test failed::$dir: go test exited $rc, $failed failed"
    rm -f "$log"; return 1
  fi
  rm -f "$log"
  # A job that exists to run what other machines cannot (go-functional-wsl2: the --net-allow relay) sets this: there a
  # NOT RUN is a failure, never a warning.
  if [ -n "$notrun" ] && [ "${NEXUS_GO_TESTS_NOT_RUN_FAILS:-}" = 1 ]; then
    echo "::error title=A Go test part did not run::$dir: NOT RUN in a job that must run it (NEXUS_GO_TESTS_NOT_RUN_FAILS=1)"
    return 1
  fi
  if [ "$skipped" -ne 0 ]; then
    echo "::error title=A Go test was skipped::$dir: $skipped skipped, and no test is ever skipped: make it run here, or move it to a job that can run it"
    return 1
  fi
  if [ "$passed" -eq 0 ]; then
    echo "::error title=No Go test ran::$dir: the selection ($*) ran no test"
    return 1
  fi
  return 0
}

if [ "${1-}" = --selftest ]; then
  bad=0
  planted=tests/ci/go-skips
  if out=$(run "$planted/pass" ./... 2>&1); then echo "go-tests, pass: passes, as planted"; else echo "::error::go-tests self-test: the pass case failed"; echo "$out"; bad=1; fi
  if out=$(run "$planted/notrun" ./... 2>&1); then echo "go-tests, notrun: passes with a warning, as planted"; else echo "::error::go-tests self-test: the notrun case failed without NEXUS_GO_TESTS_NOT_RUN_FAILS"; echo "$out"; bad=1; fi
  if out=$(NEXUS_GO_TESTS_NOT_RUN_FAILS=1 run "$planted/notrun" ./... 2>&1); then
    echo "::error::go-tests self-test: the notrun case passed under NEXUS_GO_TESTS_NOT_RUN_FAILS=1; it should fail"; echo "$out"; bad=1
  else
    echo "go-tests, notrun under NEXUS_GO_TESTS_NOT_RUN_FAILS=1: fails, as planted"
  fi
  for case in skip fail none; do
    if out=$(run "$planted/$case" ./... 2>&1); then
      echo "::error::go-tests self-test: the $case case passed; it should fail"; echo "$out"; bad=1
    else
      echo "go-tests, $case: fails, as planted"
    fi
  done
  exit "$bad"
fi
run "$@"
