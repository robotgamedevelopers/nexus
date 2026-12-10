# build_unit_deploy_window_first: the server deploy (tools/nexus-deploy-main) restarts the window onto the new app
# before it applies the new window settings. 2026-12-05 (v1.0.23): the settings, which added /load, were applied to the
# running 1.0.22 window first; it refused them, and the deploy stopped before its own window restart, leaving the old
# window up and nexus-deployed-sha behind. Six things are checked, by running the script's own window_then_settings block
# (cut out between its BEGIN and END lines, never a copy of it) with fake hooks that record each call:
#   1. no sign-in in flight: the app is installed, the window quits, the new one opens, the sha is recorded, and only
#      then are the settings applied; the backup of the old bundle is kept;
#   2. a sign-in whose newest line is "waiting" holds the restart: with no time to wait, one named `deploy:` line, a
#      failing return, the window neither quit nor opened, no settings applied and no sha recorded;
#   3. a sign-in that waited and then went on (a later line for its id) is not in flight;
#   4. the new window refusing the settings: a named `deploy:` line that says it is the new window, a failing return,
#      and the sha recorded all the same (the server and the window are this commit's);
#   5. an old window that never quits: a named line, nothing opened, no settings applied;
#   6. the script calls the block, and applies no client policy outside it.
#   cmake -DROOT=<repository> -DWORK=<empty folder> [-DPLANT=settings-first] -P deploy_window_first_check.cmake
# PLANT=settings-first applies the settings before the window restarts (the old order), and the check must go red
# (build_unit_deploy_window_first_detects_settings_first).
# Pure: files in WORK only, fake hooks, no network, no windows, no time beyond a few one-second polls.
cmake_minimum_required(VERSION 3.28)
if(NOT ROOT OR NOT WORK)
    message(FATAL_ERROR "deploy_window:FAIL give -DROOT=<repository> and -DWORK=<folder for this test>")
endif()
find_program(BASH bash)
find_program(GIT git)
if(NOT BASH OR NOT GIT)
    message(FATAL_ERROR "deploy_window:FAIL this check needs bash and git")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

set(script "${ROOT}/tools/nexus-deploy-main")
file(READ "${script}" text)
set(failures 0)
function(expect what)
    if(NOT (${ARGN}))
        message(STATUS "deploy_window: not as expected: ${what}")
        math(EXPR n "${failures} + 1")
        set(failures ${n} PARENT_SCOPE)
    endif()
endfunction()

string(REGEX MATCH "# BEGIN window_then_settings[^\n]*\n.*\n# END window_then_settings[^\n]*\n" block "${text}")
string(LENGTH "${block}" block_length)
expect("tools/nexus-deploy-main has a window_then_settings block" block_length GREATER 0)
if(PLANT STREQUAL "settings-first")
    string(REPLACE "  window_quit\n" "  client_policy_apply || return 1\n  window_quit\n" block "${block}")
endif()
file(WRITE "${WORK}/block.sh" "${block}")

# A repository for `git rev-parse HEAD`, a HOME with a client bundle, and fake hooks that log each call.
set(repo "${WORK}/repo")
file(MAKE_DIRECTORY "${repo}" "${WORK}/home/.nexus/client")
file(WRITE "${WORK}/home/.nexus/client/policy.bundle.json" "{\"old\": true}\n")
set(git_env GIT_CONFIG_GLOBAL=/dev/null GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@t GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@t)
execute_process(COMMAND ${CMAKE_COMMAND} -E env ${git_env} ${GIT} -C "${repo}" init -q RESULT_VARIABLE rc)
file(WRITE "${repo}/f" "one\n")
execute_process(COMMAND ${CMAKE_COMMAND} -E env ${git_env} ${GIT} -C "${repo}" add -A)
execute_process(COMMAND ${CMAKE_COMMAND} -E env ${git_env} ${GIT} -C "${repo}" commit -q -m one)
execute_process(COMMAND ${GIT} -C "${repo}" rev-parse HEAD OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE)

file(WRITE "${WORK}/run.sh" [=[#!/bin/bash
set -euo pipefail
source "$WORK/block.sh"
calls="$CASE/calls"; state="$CASE/window"; : > "$calls"; echo running > "$state"
nexus_update_client() { echo update_client >> "$calls"; }
window_quit() { echo quit >> "$calls"; [ "${STUCK:-0}" = 1 ] || echo gone > "$state"; }
window_open() { echo open >> "$calls"; echo running > "$state"; }
window_running() { [ "$(cat "$state")" = running ]; }
client_policy_apply() {
  echo "apply $( [ -f "$CASE/nexus-deployed-sha" ] && echo after-sha || echo before-sha ) window=$(cat "$state")" >> "$calls"
  [ "${REFUSE:-0}" = 1 ] && { echo "nexus-policy: the window refused this client policy"; return 1; }
  return 0
}
cd "$REPO"
SIGNIN_WAIT=${SIGNIN_WAIT:-0} SIGNIN_POLL=1 WINDOW_WAIT=2 WINDOW_SETTLE=0 window_then_settings abc12345 "$CASE" "$CASE/server.log"
]=])

# run_case <name> <server log text> [VAR=value ...]: runs the block; sets OUT, RC and CALLS.
function(run_case name log)
    set(case "${WORK}/${name}")
    file(MAKE_DIRECTORY "${case}")
    file(WRITE "${case}/server.log" "${log}")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env HOME=${WORK}/home WORK=${WORK} CASE=${case} REPO=${repo} ${ARGN}
        ${BASH} "${WORK}/run.sh" RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    file(READ "${case}/calls" calls)
    set(OUT "${out}${err}" PARENT_SCOPE)
    set(RC "${rc}" PARENT_SCOPE)
    set(CALLS "${calls}" PARENT_SCOPE)
    set(CASE_DIR "${case}" PARENT_SCOPE)
endfunction()

set(quiet "2026-12-05T20:00:00.000Z nexus-server: session 4: the account grok-main is signed in\n")
set(waiting "${quiet}2026-12-03T23:32:59.297Z nexus-server: sign-in 116: claude-main: claude sign-in started, process 32090\n2026-12-03T23:32:59.809Z nexus-server: sign-in 116: claude-main: waiting\n")
set(went_on "${waiting}2026-12-03T23:33:05.132Z nexus-server: sign-in 116: claude-main: captured\n")

# 1. nothing in flight: install, quit, open, sha, then the settings, on the new window.
run_case(plain "${quiet}")
expect("1: returns 0 (${OUT})" RC EQUAL 0)
expect("1: the window restarts before the settings, which go to the new window, after the sha is recorded (${CALLS})"
    CALLS STREQUAL "update_client\nquit\nopen\napply after-sha window=running\n")
expect("1: the sha is recorded" EXISTS "${CASE_DIR}/nexus-deployed-sha")
if(EXISTS "${CASE_DIR}/nexus-deployed-sha")
    file(READ "${CASE_DIR}/nexus-deployed-sha" sha)
    string(STRIP "${sha}" sha)
    expect("1: the recorded sha is HEAD" sha STREQUAL head)
endif()
expect("1: the old bundle is kept" EXISTS "${CASE_DIR}/client-policy-bak-abc12345.json")
expect("1: says the window restarted and the settings applied (${OUT})" OUT MATCHES "deploy: the window restarted onto abc12345" AND OUT MATCHES "deploy: client policy applied from abc12345")

# 2. a sign-in in flight holds the restart.
run_case(signin "${waiting}")
expect("2: fails (${OUT})" NOT RC EQUAL 0)
expect("2: one named line for the waiting sign-in (${OUT})" OUT MATCHES "deploy: sign-in 116 still waiting")
expect("2: only the app is installed: no quit, open or settings (${CALLS})" CALLS STREQUAL "update_client\n")
expect("2: no sha recorded" NOT EXISTS "${CASE_DIR}/nexus-deployed-sha")

# 3. a sign-in that went on is not in flight.
run_case(went_on "${went_on}")
expect("3: returns 0 (${OUT})" RC EQUAL 0)
expect("3: the window restarts (${CALLS})" CALLS STREQUAL "update_client\nquit\nopen\napply after-sha window=running\n")

# 4. the new window refuses the settings: loud, and the sha still recorded.
run_case(refused "${quiet}" REFUSE=1)
expect("4: fails (${OUT})" NOT RC EQUAL 0)
expect("4: says the new window refused this commit's own settings (${OUT})" OUT MATCHES "deploy: the new window \\(abc12345\\) refused")
expect("4: the window restarted before the settings (${CALLS})" CALLS STREQUAL "update_client\nquit\nopen\napply after-sha window=running\n")
expect("4: the sha is recorded all the same" EXISTS "${CASE_DIR}/nexus-deployed-sha")

# 5. an old window that never quits: named, nothing opened, nothing applied.
run_case(stuck "${quiet}" STUCK=1)
expect("5: fails (${OUT})" NOT RC EQUAL 0)
expect("5: says the old window did not quit (${OUT})" OUT MATCHES "deploy: the old window did not quit")
expect("5: nothing opened or applied (${CALLS})" CALLS STREQUAL "update_client\nquit\n")

# 6. the script calls the block, and applies the client policy nowhere else.
expect("6: the script calls window_then_settings" text MATCHES "\nwindow_then_settings \"\\$SHA\" \"\\$WORK\" \"\\$DIR/server.log\" \\|\\| exit 1\n")
string(REGEX MATCHALL "nexus-policy apply client" applies "${text}")
list(LENGTH applies napplies)
expect("6: one client policy apply in the script, the hook's (${napplies})" napplies EQUAL 1)

if(failures GREATER 0)
    message(FATAL_ERROR "deploy_window:FAIL ${failures} expectation(s) not met")
endif()
message(STATUS "deploy_window:PASS")
