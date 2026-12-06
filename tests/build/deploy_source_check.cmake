# build_unit_deploy_source: the server deploy (tools/nexus-deploy-main) refreshes drivers/source and writes
# NEXUS-SOURCE matching src/server/setup.cpp stageSource (re-eec03a90 / rough-edges staging).
# Pure: files in WORK only, no network, no time, no sockets.
cmake_minimum_required(VERSION 3.28)
if(NOT ROOT OR NOT WORK)
    message(FATAL_ERROR "deploy_source:FAIL give -DROOT=<repository> and -DWORK=<folder for this test>")
endif()
find_program(BASH bash)
find_program(GIT git)
find_program(PYTHON3 python3)
if(NOT BASH OR NOT GIT OR NOT PYTHON3)
    message(FATAL_ERROR "deploy_source:FAIL this check needs bash, git and python3")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

set(script "${ROOT}/tools/nexus-deploy-main")
file(READ "${script}" text)
set(failures 0)
function(expect what)
    if(NOT (${ARGN}))
        message(STATUS "deploy_source: not as expected: ${what}")
        math(EXPR n "${failures} + 1")
        set(failures ${n} PARENT_SCOPE)
    endif()
endfunction()

string(REGEX MATCH "# BEGIN stage_source[^\n]*\n.*\n# END stage_source[^\n]*\n" block "${text}")
string(LENGTH "${block}" block_length)
expect("tools/nexus-deploy-main has a stage_source block" block_length GREATER 0)
expect("tools/nexus-deploy-main calls stage_source before builds hash"
    text MATCHES "stage_source \"\\\$PWD\" \"\\\$S\".*server builds hash")
file(WRITE "${WORK}/block.sh" "${block}")

set(repo "${WORK}/repo")
set(stage "${WORK}/stage")
file(MAKE_DIRECTORY "${repo}/docs" "${stage}/drivers/source")
file(WRITE "${stage}/drivers/source/stale.txt" "old snapshot\n")
file(WRITE "${repo}/CMakeLists.txt" "cmake_minimum_required(VERSION 3.28)\nproject(nexus VERSION 1.0.30 LANGUAGES CXX)\n")
file(WRITE "${repo}/docs/rough-edges-fixed.txt" "re-deadbeef  fixed\n")
file(WRITE "${repo}/removed.txt" "gone\n")
file(WRITE "${repo}/untracked.txt" "ignore\n")
set(git_env GIT_CONFIG_GLOBAL=/dev/null GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@t GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@t)
execute_process(COMMAND ${CMAKE_COMMAND} -E env ${git_env} ${GIT} -C "${repo}" init -q RESULT_VARIABLE rc)
execute_process(COMMAND ${CMAKE_COMMAND} -E env ${git_env} ${GIT} -C "${repo}" add CMakeLists.txt docs/rough-edges-fixed.txt removed.txt)
execute_process(COMMAND ${CMAKE_COMMAND} -E env ${git_env} ${GIT} -C "${repo}" commit -q -m init)
execute_process(COMMAND ${GIT} -C "${repo}" rev-parse HEAD OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE)

file(WRITE "${WORK}/run.sh" [=[#!/bin/bash
set -euo pipefail
source "$WORK/block.sh"
stage_source "$REPO" "$STAGE"
]=])
execute_process(COMMAND ${CMAKE_COMMAND} -E env WORK=${WORK} REPO=${repo} STAGE=${stage} ${BASH} "${WORK}/run.sh"
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
expect("stage_source exits 0 (${out}${err})" rc EQUAL 0)
expect("stale file removed" NOT EXISTS "${stage}/drivers/source/stale.txt")
expect("untracked file not copied" NOT EXISTS "${stage}/drivers/source/untracked.txt")
expect("tracked files copied" EXISTS "${stage}/drivers/source/docs/rough-edges-fixed.txt")
expect("NEXUS-SOURCE written" EXISTS "${stage}/drivers/source/NEXUS-SOURCE")
if(EXISTS "${stage}/drivers/source/NEXUS-SOURCE")
    file(READ "${stage}/drivers/source/NEXUS-SOURCE" meta)
    set(expected "commit ${head}\nchanges none\nversion 1.0.30\nfiles 3\n")
    expect("NEXUS-SOURCE matches clean state (got: ${meta})" meta STREQUAL "${expected}")
endif()

# Removing a tracked file and editing another skips the missing path and reports changes uncommitted.
file(REMOVE "${repo}/removed.txt")
file(APPEND "${repo}/docs/rough-edges-fixed.txt" "re-cafebabe  also fixed\n")
execute_process(COMMAND ${CMAKE_COMMAND} -E env WORK=${WORK} REPO=${repo} STAGE=${stage} ${BASH} "${WORK}/run.sh"
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
expect("second stage_source exits 0 (${out}${err})" rc EQUAL 0)
expect("deleted tracked file skipped" NOT EXISTS "${stage}/drivers/source/removed.txt")
if(EXISTS "${stage}/drivers/source/NEXUS-SOURCE")
    file(READ "${stage}/drivers/source/NEXUS-SOURCE" meta2)
    set(expected2 "commit ${head}\nchanges uncommitted\nversion 1.0.30\nfiles 2\n")
    expect("NEXUS-SOURCE matches uncommitted state (got: ${meta2})" meta2 STREQUAL "${expected2}")
endif()

if(NOT failures EQUAL 0)
    message(FATAL_ERROR "deploy_source:FAIL ${failures} assertion(s) failed")
endif()
message(STATUS "deploy_source:PASS")
