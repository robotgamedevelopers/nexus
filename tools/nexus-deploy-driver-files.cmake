# The files the claude driver's build copies from drivers/rpc/nexus_rpc into dist/src, read from the driver's own
# package.json (its `build` script names them in one list), never from a list of the deploy's own. The server deploy
# (tools/nexus-deploy-main) runs tsc itself and then this, so a file the driver adds, drops or renames is followed with
# no change to the deploy (2026-12-03: 1.0.10 renamed broker_tools.json to tools.json and a deploy that copied a fixed
# list failed with "claude driver build failed").
#   cmake -DDRIVER=<drivers/claude> -DFROM=<drivers/rpc/nexus_rpc> -DTO=<drivers/claude/dist/src> \
#         -P nexus-deploy-driver-files.cmake
# Fails, with the cause, when package.json has no list, the list is empty, or a listed file is missing from FROM.
# Pure: reads and copies files, no network, no time. Tested by build_unit_deploy_driver_files*.
cmake_minimum_required(VERSION 3.28)
if(NOT DRIVER OR NOT FROM OR NOT TO)
    message(FATAL_ERROR "deploy_files:FAIL give -DDRIVER=<drivers/claude> -DFROM=<nexus_rpc folder> -DTO=<dist/src>")
endif()
if(NOT EXISTS "${DRIVER}/package.json")
    message(FATAL_ERROR "deploy_files:FAIL ${DRIVER}/package.json does not exist")
endif()
file(READ "${DRIVER}/package.json" package)
string(JSON build ERROR_VARIABLE err GET "${package}" scripts build)
if(err)
    message(FATAL_ERROR "deploy_files:FAIL ${DRIVER}/package.json has no scripts.build: ${err}")
endif()
if(NOT build MATCHES "\\[([^]]*)\\]")
    message(FATAL_ERROR "deploy_files:FAIL scripts.build in ${DRIVER}/package.json has no copy list")
endif()
string(REGEX MATCHALL "'[^']+'" quoted "${CMAKE_MATCH_1}")
if(NOT quoted)
    message(FATAL_ERROR "deploy_files:FAIL the copy list in ${DRIVER}/package.json is empty")
endif()
file(MAKE_DIRECTORY "${TO}")
foreach(q IN LISTS quoted)
    string(REGEX REPLACE "^'|'$" "" name "${q}")
    if(name STREQUAL "" OR name MATCHES "^/" OR name MATCHES "\\\\" OR name MATCHES "(^|/)\\.\\.(/|$)")
        message(FATAL_ERROR "deploy_files:FAIL unsafe filename in ${DRIVER}/package.json: ${name}")
    endif()
    if(NOT EXISTS "${FROM}/${name}")
        message(FATAL_ERROR "deploy_files:MISSING ${name}: ${DRIVER}/package.json lists it but ${FROM} has no such file")
    endif()
    file(COPY_FILE "${FROM}/${name}" "${TO}/${name}")
    message(STATUS "deploy_files:COPIED ${name}")
endforeach()
