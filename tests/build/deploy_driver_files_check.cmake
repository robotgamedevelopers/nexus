# build_unit_deploy_driver_files: the server deploy copies the claude driver's non-compiled files by the list in the
# driver's package.json and by no list of its own (2026-12-03: a deploy script's fixed list named broker_tools.json
# after 1.0.10 renamed it to tools.json, and the deploy failed). Four things are checked on files in a folder of this
# test's own:
#   1. the real drivers/claude/package.json: every file it lists exists in drivers/rpc/nexus_rpc and is copied;
#   2. a fixture package.json that lists a file no fixed list could know: it is copied (so the list is read, not kept);
#   3. tools/nexus-deploy-main names no file git tracks in drivers/rpc/nexus_rpc that is not code (a fixed list in the
#      script); a __pycache__ or a stray untracked file there is ignored (3b proves both on a repository of its own);
#   4. a package.json that names a file that is not there fails, with its name.
#   cmake -DROOT=<repository> -DWORK=<empty folder> [-DPLANT=renamed|hardcoded] -P deploy_driver_files_check.cmake
# PLANT makes one of the failures real, and the check must go red with it (build_unit_deploy_driver_files_detects_*):
#   renamed    the fixture package.json lists a file the source folder lacks, as 1.0.10's rename left a list behind;
#   hardcoded  the deploy script under test copies a rpc file by a fixed name.
# Pure: files in WORK only, no network, no time, no sockets.
cmake_minimum_required(VERSION 3.28)
if(NOT ROOT OR NOT WORK)
    message(FATAL_ERROR "deploy_files:FAIL give -DROOT=<repository> and -DWORK=<folder for this test>")
endif()
set(helper "${ROOT}/tools/nexus-deploy-driver-files.cmake")
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

function(run_helper driver from to out_rc out_text)
    execute_process(COMMAND ${CMAKE_COMMAND} "-DDRIVER=${driver}" "-DFROM=${from}" "-DTO=${to}" -P "${helper}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE o ERROR_VARIABLE e)
    set(${out_rc} "${rc}" PARENT_SCOPE)
    set(${out_text} "${o}${e}" PARENT_SCOPE)
endfunction()

# 1. the real list
run_helper("${ROOT}/drivers/claude" "${ROOT}/drivers/rpc/nexus_rpc" "${WORK}/real" rc text)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "deploy_files:FAIL the real drivers/claude/package.json list does not copy: ${text}")
endif()
string(REGEX MATCHALL "deploy_files:COPIED [^\n]*" copied "${text}")
if(NOT copied)
    message(FATAL_ERROR "deploy_files:FAIL the real list copied nothing: ${text}")
endif()
foreach(c IN LISTS copied)
    string(REPLACE "deploy_files:COPIED " "" name "${c}")
    if(NOT EXISTS "${WORK}/real/${name}")
        message(FATAL_ERROR "deploy_files:FAIL ${name} was reported copied and is not in ${WORK}/real")
    endif()
endforeach()

# 2. a listed file no fixed list could know is copied; the list is read from package.json
set(fx "${WORK}/fixture")
file(MAKE_DIRECTORY "${fx}/driver" "${fx}/rpc")
file(WRITE "${fx}/rpc/a.txt" "a\n")
file(WRITE "${fx}/rpc/brand_new.json" "{}\n")
set(second "brand_new.json")
if(PLANT STREQUAL "renamed")
    set(second "renamed_brand_new.json")
endif()
file(WRITE "${fx}/driver/package.json"
    "{\"scripts\":{\"build\":\"tsc -p tsconfig.json && node -e \\\"for (const f of ['a.txt', '${second}']) cp(f)\\\"\"}}\n")
run_helper("${fx}/driver" "${fx}/rpc" "${fx}/out" rc text)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "deploy_files:FAIL the fixture list does not copy: ${text}")
endif()
foreach(name a.txt brand_new.json)
    if(NOT EXISTS "${fx}/out/${name}")
        message(FATAL_ERROR "deploy_files:FAIL ${name} listed in the fixture package.json was not copied")
    endif()
endforeach()

# 3. the deploy script holds no list of its own: no name of a tracked non-code file of nexus_rpc appears in it. Only
# what git tracks counts, so what a developer has run in the checkout (a __pycache__, a stray file) never changes the
# result. A tree with no git (a source archive) falls back to its plain files, minus bytecode, and says so.
function(script_names_data_file repo reldir text out)
    execute_process(COMMAND git -C "${repo}" ls-files -- "${reldir}" RESULT_VARIABLE rc OUTPUT_VARIABLE listed
        ERROR_VARIABLE err)
    set(names "")
    if(rc EQUAL 0 AND listed)
        string(REGEX REPLACE "\n$" "" listed "${listed}")
        string(REPLACE "\n" ";" listed "${listed}")
        foreach(path IN LISTS listed)
            
            get_filename_component(base "${path}" NAME)
            list(APPEND names "${base}")
        endforeach()
    else()
        message(STATUS "deploy_files:NOTE no tracked list for ${reldir} (${err}); using its plain files")
        file(GLOB entries LIST_DIRECTORIES false RELATIVE "${repo}/${reldir}" "${repo}/${reldir}/*")
        foreach(e IN LISTS entries)
            if(NOT e MATCHES "\\.pyc$")
                list(APPEND names "${e}")
            endif()
        endforeach()
    endif()
    set(found "")
    foreach(n IN LISTS names)
        string(FIND "${text}" "${n}" at)
        if(NOT n MATCHES "\\.py$" AND NOT at EQUAL -1)
            set(found "${n}")
            break()
        endif()
    endforeach()
    if(found STREQUAL "" AND text MATCHES "nexus_rpc/[A-Za-z0-9_.-]+\\.(txt|json)")
        set(found "${CMAKE_MATCH_0}")
    endif()
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

file(READ "${ROOT}/tools/nexus-deploy-main" script)
if(PLANT STREQUAL "hardcoded")
    string(APPEND script "cp ../rpc/nexus_rpc/broker_tools.json dist/src/broker_tools.json\n")
endif()
script_names_data_file("${ROOT}" drivers/rpc/nexus_rpc "${script}" named)
if(NOT named STREQUAL "")
    message(FATAL_ERROR "deploy_files:FAIL tools/nexus-deploy-main names ${named}: the copy list is the driver's "
        "package.json, never a list in the script")
endif()
if(NOT script MATCHES "nexus-deploy-driver-files\\.cmake")
    message(FATAL_ERROR "deploy_files:FAIL tools/nexus-deploy-main does not run tools/nexus-deploy-driver-files.cmake")
endif()

# 3b. the same scan on a git repository of this test's own: an untracked __pycache__ (with bytecode) and an untracked
# stray file are not data files and are named freely by a script; a tracked data file is, and fails it.
set(gr "${WORK}/gitrepo")
file(MAKE_DIRECTORY "${gr}/rpc/__pycache__")
file(WRITE "${gr}/rpc/tracked.json" "{}\n")
file(WRITE "${gr}/rpc/code.py" "x = 1\n")
execute_process(COMMAND git -C "${gr}" init -q RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "deploy_files:FAIL git init in ${gr} failed: ${err}")
endif()
execute_process(COMMAND git -C "${gr}" add rpc/tracked.json rpc/code.py RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "deploy_files:FAIL git add in ${gr} failed: ${err}")
endif()
file(WRITE "${gr}/rpc/__pycache__/code.cpython-313.pyc" "x")
file(WRITE "${gr}/rpc/stray.txt" "stray\n")
script_names_data_file("${gr}" rpc "rsync --exclude __pycache__ ; rm stray.txt ; code.cpython-313.pyc" named)
if(NOT named STREQUAL "")
    message(FATAL_ERROR "deploy_files:FAIL an untracked __pycache__ or stray file was counted as a data file: ${named}")
endif()
script_names_data_file("${gr}" rpc "cp rpc/tracked.json out" named)
if(NOT named STREQUAL "tracked.json")
    message(FATAL_ERROR "deploy_files:FAIL a tracked data file named in a script was not found (got '${named}')")
endif()

# 4. a listed file that is not there fails and says which
file(WRITE "${fx}/driver/package.json"
    "{\"scripts\":{\"build\":\"node -e \\\"for (const f of ['a.txt', 'gone.json']) cp(f)\\\"\"}}\n")
run_helper("${fx}/driver" "${fx}/rpc" "${fx}/out2" rc text)
if(rc EQUAL 0 OR NOT text MATCHES "deploy_files:MISSING gone\\.json")
    message(FATAL_ERROR "deploy_files:FAIL a listed file that is missing did not fail by name (rc ${rc}): ${text}")
endif()
message(STATUS "deploy_files:PASS")
