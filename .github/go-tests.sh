#!/usr/bin/env bash
# go test for CI, as .github/ctest.sh is ctest's: runs `go test -json -count=1 <args>` in a module's directory and
# fails on a failed test, on any skipped test (no test is ever skipped: a test that cannot run here belongs to a job
# that can run it) and on a run of no tests at all. Prints each package's result and the counts.
#
#   bash .github/go-tests.sh <module-dir> [go test arguments...]   e.g. tools/secrets -tags functional ./...
#
# Go is the runner machine's (on the PATH or ~/sdk/bin/go), with GOTOOLCHAIN=local. Planted cases:
# tests/ci/go-skips (bash .github/go-tests.sh --selftest).
#
# A hang shows where it is: every run has an explicit -timeout (NEXUS_GO_TEST_TIMEOUT, default 100s, under the jobs'
# 2-minute limit; an argument -timeout of the caller's wins) and GOTRACEBACK=all, and when the timeout fires the
# panic, the tests still running and every goroutine's stack are printed whole.
set -uo pipefail

run() {
  local dir=$1
  shift
  local go log rc passed failed skipped
  go=$(command -v go || echo "$HOME/sdk/bin/go")
  log=$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/go-tests.XXXXXX")
  local timeout=()
  case " $* " in *" -timeout "*|*" -timeout="*) ;; *) timeout=(-timeout "${NEXUS_GO_TEST_TIMEOUT:-100s}") ;; esac
  (cd "$dir" && GOTRACEBACK=all GOTOOLCHAIN=local "$go" test -json -count=1 "${timeout[@]}" "$@") > "$log" 2>&1
  rc=$?
  if grep -q 'panic: test timed out' "$log"; then
    echo "::error title=go test timed out::$dir: a test ran past ${NEXUS_GO_TEST_TIMEOUT:-100s}; the tests still running and every goroutine follow"
    grep -E '"Action":"output"' "$log" | sed -E 's/.*"Output":"(.*)"}$/\1/' | sed 's/\\n$//; s/\\t/\t/g; s/\\"/"/g' \
      | sed -n '/panic: test timed out/,$p'
  fi
  # Each test's own result lines (they carry "Test"); a package's lines do not.
  passed=$(grep -c '"Action":"pass".*"Test":' "$log")
  failed=$(grep -c '"Action":"fail".*"Test":' "$log")
  skipped=$(grep -c '"Action":"skip".*"Test":' "$log")
  grep -E '"Action":"(pass|fail|skip)"' "$log" | grep -v '"Test":' | sed -E 's/.*"Action":"([a-z]+)".*"Package":"([^"]*)".*/\2: \1/'
  grep '"Action":"skip".*"Test":' "$log" | sed -E 's/.*"Test":"([^"]*)".*/skipped: \1/'
  echo "$dir: $passed passed, $failed failed, $skipped skipped"
  if [ "$rc" -ne 0 ] || [ "$failed" -ne 0 ]; then
    grep -v '^{' "$log" | head -50
    grep -E '"Action":"(build-)?output"' "$log" | sed -E 's/.*"Output":"(.*)"}$/\1/' | sed 's/\\n$//; s/\\t/\t/g; s/\\"/"/g' | tail -80
    echo "::error title=go test failed::$dir: go test exited $rc, $failed failed"
    rm -f "$log"; return 1
  fi
  rm -f "$log"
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
  if out=$(NEXUS_GO_TEST_TIMEOUT=2s run "$planted/hang" ./... 2>&1); then
    echo "::error::go-tests self-test: the hang case passed; it should time out"; echo "$out"; bad=1
  elif ! grep -q 'TestHangs' <<< "$out" || ! grep -q 'goroutine' <<< "$out"; then
    echo "::error::go-tests self-test: the hang case timed out without naming the test and the goroutines"; echo "$out"; bad=1
  else
    echo "go-tests, hang: times out with the running test and its goroutines, as planted"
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
