# nexus v2 cross-OS server + client compatibility, packaging, IOSurface/shm & live hot-swap cutover harness.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_cutover VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

option(NEXUS_CUTOVER_TESTS "Register cutover E2E CTest suite" ON)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(cutover_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(cutover_warnings /W4 /WX /permissive- /utf-8 /w44061 /w44062)
    endif()
else()
    set(cutover_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NEXUS_CORE_MODELS OFF CACHE BOOL "" FORCE)
set(NEXUS_APP_TESTS OFF CACHE BOOL "" FORCE)
set(NEXUS_APP_MODELS OFF CACHE BOOL "" FORCE)
set(APP_STORE_TESTS OFF CACHE BOOL "" FORCE)
set(APP_STORE_MODELS OFF CACHE BOOL "" FORCE)
set(NEXUS_APP_BUS_TESTS OFF CACHE BOOL "" FORCE)
set(NEXUS_APP_BUS_MODELS OFF CACHE BOOL "" FORCE)
set(NEXUS_WALL_TESTS OFF CACHE BOOL "" FORCE)
set(NEXUS_WALL_MODELS OFF CACHE BOOL "" FORCE)
set(APP_DRIVERS_TESTS OFF CACHE BOOL "" FORCE)
set(APP_DRIVERS_MODELS OFF CACHE BOOL "" FORCE)
set(APP_SYNC_TESTS OFF CACHE BOOL "" FORCE)
set(APP_SYNC_MODELS OFF CACHE BOOL "" FORCE)
set(APP_WINDOW_TESTS OFF CACHE BOOL "" FORCE)
set(APP_WINDOW_MODELS OFF CACHE BOOL "" FORCE)
set(NEXUS_STARLARK_TESTS OFF CACHE BOOL "" FORCE)
set(NEXUS_STARLARK_MODELS OFF CACHE BOOL "" FORCE)
set(APP_UI_KIT_TESTS OFF CACHE BOOL "" FORCE)
set(APP_UI_KIT_MODELS OFF CACHE BOOL "" FORCE)
set(APP_BRIDGE_TESTS ${NEXUS_CUTOVER_TESTS} CACHE BOOL "" FORCE)

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/app_build" EXCLUDE_FROM_ALL)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../store" "${CMAKE_CURRENT_BINARY_DIR}/store_build" EXCLUDE_FROM_ALL)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../bus" "${CMAKE_CURRENT_BINARY_DIR}/bus_build" EXCLUDE_FROM_ALL)
if(NOT TARGET nexus_app_wall)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../wall" "${CMAKE_CURRENT_BINARY_DIR}/wall_build" EXCLUDE_FROM_ALL)
endif()
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../drivers" "${CMAKE_CURRENT_BINARY_DIR}/drivers_build" EXCLUDE_FROM_ALL)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../sync" "${CMAKE_CURRENT_BINARY_DIR}/sync_build" EXCLUDE_FROM_ALL)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../window" "${CMAKE_CURRENT_BINARY_DIR}/window_build" EXCLUDE_FROM_ALL)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../ui_kit" "${CMAKE_CURRENT_BINARY_DIR}/ui_kit_build" EXCLUDE_FROM_ALL)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../application" "${CMAKE_CURRENT_BINARY_DIR}/application_build")

# Generated Nexus.schema table wire runtime (schema/gen/NexusTable.cpp).
add_library(nexus_cutover_wire_schema STATIC "${CMAKE_CURRENT_SOURCE_DIR}/../../schema/gen/NexusTable.cpp")
target_include_directories(nexus_cutover_wire_schema PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../schema/gen")
if(MSVC)
    target_compile_options(nexus_cutover_wire_schema PRIVATE /W3 /wd4305 /wd4061 /wd4062)
else()
    target_compile_options(nexus_cutover_wire_schema PRIVATE -Wno-switch-enum)
endif()

# Candidate DSOs backed by real nexus_app_bridge (A11 + ui_kit + Starlark + IOSurface/shm + Handover + OverlayController).
add_library(nexus_app_cutover_b SHARED ../application/application_dso_entry.cpp)
target_compile_definitions(nexus_app_cutover_b PRIVATE
    NEXUS_APP_MODULE_EXPORTS
    NEXUS_CANDIDATE_VERSION="2.0.1"
    NEXUS_CANDIDATE_TAG="v2.0.1-upgrade"
    NEXUS_CANDIDATE_ACCENT_RGBA=0x3FB950FFu
    NEXUS_CANDIDATE_CRASH_PROBATION=0)
target_link_libraries(nexus_app_cutover_b PRIVATE nexus_app_bridge)
target_compile_options(nexus_app_cutover_b PRIVATE ${cutover_warnings})
set_target_properties(nexus_app_cutover_b PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_library(nexus_app_cutover_c_crash SHARED ../application/application_dso_entry.cpp)
target_compile_definitions(nexus_app_cutover_c_crash PRIVATE
    NEXUS_APP_MODULE_EXPORTS
    NEXUS_CANDIDATE_VERSION="2.0.2"
    NEXUS_CANDIDATE_TAG="v2.0.2-crash"
    NEXUS_CANDIDATE_ACCENT_RGBA=0xF85149FFu
    NEXUS_CANDIDATE_CRASH_PROBATION=1)
target_link_libraries(nexus_app_cutover_c_crash PRIVATE nexus_app_bridge)
target_compile_options(nexus_app_cutover_c_crash PRIVATE ${cutover_warnings})
set_target_properties(nexus_app_cutover_c_crash PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

# Corrupt core executable for T4 & bad 2.0.1 boot fallback verification.
add_executable(nexus_core_corrupt corrupt_core_main.cpp)
target_compile_options(nexus_core_corrupt PRIVATE ${cutover_warnings})
set_target_properties(nexus_core_corrupt PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

if(APPLE)
    foreach(t nexus_app_cutover_b nexus_app_cutover_c_crash nexus_core_corrupt)
        add_custom_command(TARGET ${t} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign - --timestamp=none "$<TARGET_FILE:${t}>"
            COMMENT "Ad-hoc sign ${t}")
    endforeach()
endif()

add_executable(nexus_cutover_e2e
    cutover_e2e.cpp
    service_validator.cpp)
add_dependencies(nexus_cutover_e2e
    nexus_core
    nexus_application_bridge
    nexus_app_cutover_b
    nexus_app_cutover_c_crash
    nexus_core_corrupt)
if(APPLE)
    add_dependencies(nexus_cutover_e2e nexus_app)
endif()

target_include_directories(nexus_cutover_e2e PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    "${CMAKE_CURRENT_SOURCE_DIR}/../../core"
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
    "${CMAKE_CURRENT_SOURCE_DIR}/../application"
    "${CMAKE_CURRENT_SOURCE_DIR}/../store"
    "${CMAKE_CURRENT_SOURCE_DIR}/../bus"
    "${CMAKE_CURRENT_SOURCE_DIR}/../wall"
    "${CMAKE_CURRENT_SOURCE_DIR}/../drivers"
    "${CMAKE_CURRENT_SOURCE_DIR}/../sync"
    "${CMAKE_CURRENT_SOURCE_DIR}/../window"
    "${CMAKE_CURRENT_SOURCE_DIR}/../starlark"
    "${CMAKE_CURRENT_SOURCE_DIR}/../ui_kit")
target_compile_definitions(nexus_cutover_e2e PRIVATE
    NEXUS_CUTOVER_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../.."
    NEXUS_CUTOVER_CORE_BIN="$<TARGET_FILE:nexus_core>"
    NEXUS_CUTOVER_CLI_BIN="$<TARGET_FILE_DIR:nexus_core>/nexus-core${CMAKE_EXECUTABLE_SUFFIX}"
    NEXUS_CUTOVER_CORRUPT_CORE_BIN="$<TARGET_FILE:nexus_core_corrupt>"
    NEXUS_CUTOVER_APP_A_DSO="$<TARGET_FILE:nexus_application_bridge>"
    NEXUS_CUTOVER_APP_B_DSO="$<TARGET_FILE:nexus_app_cutover_b>"
    NEXUS_CUTOVER_APP_C_DSO="$<TARGET_FILE:nexus_app_cutover_c_crash>")
if(APPLE)
    target_compile_definitions(nexus_cutover_e2e PRIVATE
        NEXUS_CUTOVER_MACOS_APP_BUNDLE="$<TARGET_BUNDLE_DIR:nexus_app>")
endif()

target_link_libraries(nexus_cutover_e2e PRIVATE
    nexus_cutover_wire_schema
    nexus_app_bridge
    nexus_app_drivers
    nexus_app_wall
    nexus_app_broker
    nexus_app_bus
    nexus_core_rescue
    nexus_core_window
    nexus_core_supervisor
    nexus_core_interface
    nexus_core_held
    nexus_core_link
    nexus_core_record
    nexus_core_boot
    nexus_core_crypto
    nexus_core_platform)
if(UNIX AND NOT APPLE)
    target_link_libraries(nexus_cutover_e2e PRIVATE util pthread)
endif()
target_compile_options(nexus_cutover_e2e PRIVATE ${cutover_warnings})
set_target_properties(nexus_cutover_e2e PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

if(APPLE)
    add_custom_command(TARGET nexus_cutover_e2e POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - --timestamp=none "$<TARGET_FILE:nexus_cutover_e2e>"
        COMMENT "Ad-hoc sign nexus_cutover_e2e")
endif()

if(NEXUS_CUTOVER_TESTS)
    enable_testing()
    foreach(t service t2 t3 t4)
        add_test(NAME cutover_${t} COMMAND nexus_cutover_e2e --test ${t})
        set_tests_properties(cutover_${t} PROPERTIES TIMEOUT 45)
    endforeach()
    # T1 on every pull request: the wire, the blob and five live Starlark edits, each exactly one round of protocol
    # work (one server reload, its reply sent in that same server tick, the same number of sync messages for every
    # edit; a planted extra round trip must show), with the round trip printed but not held to its 100 ms budget,
    # which failed loaded pull-request runners for changes that never touched it. cutover_t1_rtt, labelled nightly, holds the budget: the nightly's v2-nightly-tier runs it.
    add_test(NAME cutover_t1 COMMAND nexus_cutover_e2e --test t1 --no-rtt-budget)
    set_tests_properties(cutover_t1 PROPERTIES TIMEOUT 45)
    add_test(NAME cutover_t1_rtt COMMAND nexus_cutover_e2e --test t1)
    set_tests_properties(cutover_t1_rtt PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE LABELS "perf;nightly")
    if(NEXUS_TLC_UNCAPPED)
        set_tests_properties(cutover_t1_rtt PROPERTIES TIMEOUT 0)
    endif()
    add_test(NAME cutover_packaging_and_swap_e2e_test COMMAND nexus_cutover_e2e --test packaging_and_swap)
    set_tests_properties(cutover_packaging_and_swap_e2e_test PROPERTIES TIMEOUT 60)
endif()
