# build_unit_deploy_driver_files: the server deploy copies the claude driver's non-compiled files by the list in the
# driver's package.json and by no list of its own (2026-12-03: a deploy script's fixed list named broker_tools.json
# after 1.0.10 renamed it to tools.json, and the deploy failed). Four things are checked on files in a folder of this
# test's own:
#   1. the real drivers/claude/package.json: every file it lists exists in drivers/rpc/nexus_rpc and is copied;
#   2. a fixture package.json that lists a file no fixed list could know: it is copied (so the list is read, not kept);
#   3. tools/nexus-deploy-main names no file of drivers/rpc/nexus_rpc that is not code (a fixed list in the script);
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

# 3. the deploy script holds no list of its own: no name of a non-code file of nexus_rpc appears in it
file(READ "${ROOT}/tools/nexus-deploy-main" script)
if(PLANT STREQUAL "hardcoded")
    string(APPEND script "cp ../rpc/nexus_rpc/broker_tools.json dist/src/broker_tools.json\n")
endif()
file(GLOB rpc_files RELATIVE "${ROOT}/drivers/rpc/nexus_rpc" "${ROOT}/drivers/rpc/nexus_rpc/*")
foreach(f IN LISTS rpc_files)
    if(NOT f MATCHES "\\.py$" AND script MATCHES "${f}")
        message(FATAL_ERROR "deploy_files:FAIL tools/nexus-deploy-main names ${f}: the copy list is the driver's "
            "package.json, never a list in the script")
    endif()
endforeach()
if(script MATCHES "nexus_rpc/[A-Za-z0-9_.-]+\\.(txt|json)")
    message(FATAL_ERROR "deploy_files:FAIL tools/nexus-deploy-main names a nexus_rpc file: the copy list is the "
        "driver's package.json, never a list in the script")
endif()
if(NOT script MATCHES "nexus-deploy-driver-files\\.cmake")
    message(FATAL_ERROR "deploy_files:FAIL tools/nexus-deploy-main does not run tools/nexus-deploy-driver-files.cmake")
endif()

# 4. a listed file that is not there fails and says which
file(WRITE "${fx}/driver/package.json"
    "{\"scripts\":{\"build\":\"node -e \\\"for (const f of ['a.txt', 'gone.json']) cp(f)\\\"\"}}\n")
run_helper("${fx}/driver" "${fx}/rpc" "${fx}/out2" rc text)
if(rc EQUAL 0 OR NOT text MATCHES "deploy_files:MISSING gone\\.json")
    message(FATAL_ERROR "deploy_files:FAIL a listed file that is missing did not fail by name (rc ${rc}): ${text}")
endif()
message(STATUS "deploy_files:PASS")
