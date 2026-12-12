# Stages a complete $NEXUS_CORE_HOME ({boot, current, cores/<id>/core, apps/<hash>/{application.dylib|so|dll, manifest.bin, placed}, trusted_keys})
# when NEXUS_STAGE_CORE_HOME is set at cmake --install time or invoked via `cmake -P install_cutover.cmake`.
cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED CORE_HOME OR "${CORE_HOME}" STREQUAL "")
    if(DEFINED ENV{NEXUS_STAGE_CORE_HOME} AND NOT "$ENV{NEXUS_STAGE_CORE_HOME}" STREQUAL "")
        set(CORE_HOME "$ENV{NEXUS_STAGE_CORE_HOME}")
    else()
        return()
    endif()
endif()

foreach(req CORE_BIN APP_LIB)
    if(NOT DEFINED ${req} OR NOT EXISTS "${${req}}")
        message(FATAL_ERROR "install_cutover.cmake: missing ${req} ('${${req}}')")
    endif()
endforeach()

# The app signing seeds are a secret: they come from a file only the caller may read (KEY_ID:ED32_HEX:PQ32_HEX), never
# from a default in this script (a default here is public, so anyone could sign an app the staged core trusts) and never
# on the core's command line (every user on the machine reads argv).
if(NOT DEFINED SIGN_SEEDS_FILE OR NOT EXISTS "${SIGN_SEEDS_FILE}")
    message(FATAL_ERROR "install_cutover.cmake: SIGN_SEEDS_FILE must name a 0600 file holding KEY_ID:ED32_HEX:PQ32_HEX")
endif()

set(cmd "${CORE_BIN}" install --root "${CORE_HOME}" --executable "${CORE_BIN}" --install-boot --app "${APP_LIB}" --sign-seeds-file "${SIGN_SEEDS_FILE}")
if(DEFINED SERVICE_KIND AND NOT "${SERVICE_KIND}" STREQUAL "" AND DEFINED SERVICE_PATH AND NOT "${SERVICE_PATH}" STREQUAL "")
    list(APPEND cmd --service "${SERVICE_KIND}" "${SERVICE_PATH}")
endif()

execute_process(COMMAND ${cmd} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "install_cutover.cmake: core install failed (${rc}): ${err}")
endif()
message(STATUS "nexus core cutover staged at ${CORE_HOME}: ${out}")
