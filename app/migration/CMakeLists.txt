# Nexus v1.0.38/v1.0.39 -> v2 Live State Migration & Handover Rehearsal (macOS Client + macOS/Linux Server).
cmake_minimum_required(VERSION 3.20)
project(nexus_app_migration LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(APP_MIGRATION_TESTS "Build and register app/migration unit, functional, and DST rehearsal tests" ${tests_default})
option(APP_MIGRATION_MODELS "Register app/migration TLA+ model, witness, and trace checks" OFF)
option(APP_MIGRATION_TLC_UNCAPPED "No ctest TIMEOUT on TLA+ model checks" OFF)
# The live v1 -> v2 cutover stays refused until review findings C1-C5 and H1-H3 are fixed and a build is configured
# to run it. By default, cutover, recovery and manual rollback refuse before any side effect (handover.cpp).
option(NEXUS_ENABLE_CUTOVER "Build a live v1 -> v2 cutover that runs (off: it refuses before touching anything)" OFF)
option(APP_MIGRATION_FUZZ "Build app/migration LibFuzzer target under fuzz/" OFF)
option(SANITIZED "Allow sanitizer runtime libraries in build_unit_app_migration_inputs" OFF)

if(APP_MIGRATION_FUZZ)
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(app_migration_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_migration_warnings /W4 /WX /permissive- /utf-8 /we4061 /we4062)
    endif()
else()
    set(app_migration_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

# Bring in certified Core (L1/L2/L3/L7) and Engine (A2 Store, A3 Vault, A9 Bus) without registering their tests here.
if(NOT TARGET nexus_core_platform)
    set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_CORE_MODELS OFF CACHE BOOL "" FORCE)
    set(NEXUS_CORE_FUZZ OFF CACHE BOOL "" FORCE)
    add_subdirectory(../../core core_build EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET nexus_app_store)
    set(APP_STORE_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_MODELS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_FUZZ OFF CACHE BOOL "" FORCE)
    add_subdirectory(../store store_build EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET nexus_app_vault)
    set(NEXUS_VAULT_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_VAULT_MODELS OFF CACHE BOOL "" FORCE)
    set(NEXUS_VAULT_FUZZ OFF CACHE BOOL "" FORCE)
    add_subdirectory(../vault vault_build EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET nexus_app_drivers)
    set(APP_DRIVERS_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_DRIVERS_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory(../drivers drivers_build EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET nexus_app_bus)
    set(NEXUS_APP_BUS_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_APP_BUS_MODELS OFF CACHE BOOL "" FORCE)
    set(NEXUS_APP_BUS_FUZZ OFF CACHE BOOL "" FORCE)
    add_subdirectory(../bus bus_build EXCLUDE_FROM_ALL)
endif()

if(NOT TARGET nexus_app_jobs)
    set(NEXUS_APP_JOBS_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_APP_JOBS_MODELS OFF CACHE BOOL "" FORCE)
    set(NEXUS_APP_JOBS_FUZZ OFF CACHE BOOL "" FORCE)
    add_subdirectory(../jobs jobs_build EXCLUDE_FROM_ALL)
endif()

# The jobs layer's records in the v2 store (app/engine/jobs_store.h), as the engine and the importer both write them.
add_library(nexus_app_jobs_store STATIC ../engine/jobs_store.h ../engine/jobs_store.cpp)
target_include_directories(nexus_app_jobs_store PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(nexus_app_jobs_store PUBLIC nexus_app_jobs nexus_app_store)
target_compile_options(nexus_app_jobs_store PRIVATE ${app_migration_warnings})

# v1's formats, read only: the JSON and the v1 file readers. The importer and the retired cutover both build on it.
add_library(nexus_app_migration_v1 STATIC
    v1_types.h
    v1_json.h
    v1_json.cpp
    v1_parsers.h
    v1_parsers.cpp
)
target_include_directories(nexus_app_migration_v1 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# app/common: header-only helpers shared with the bus, broker and drivers (the AI name rule).
target_include_directories(nexus_app_migration_v1 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_migration_v1 PUBLIC
    nexus_core_crypto
    nexus_core_platform
    nexus_app_store
    nexus_app_vault
)
target_compile_options(nexus_app_migration_v1 PRIVATE ${app_migration_warnings})

add_library(nexus_app_migration STATIC
    handover.h
    handover.cpp
)
target_include_directories(nexus_app_migration PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# app/common: header-only helpers shared with the bus, broker and drivers (the AI name rule).
target_include_directories(nexus_app_migration PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_migration PUBLIC
    nexus_app_migration_v1
    nexus_core_supervisor
    nexus_core_crypto
    nexus_core_platform
    nexus_app_store
    nexus_app_vault
    nexus_app_bus
)
target_compile_options(nexus_app_migration PRIVATE ${app_migration_warnings})
if(NEXUS_ENABLE_CUTOVER)
    target_compile_definitions(nexus_app_migration PRIVATE NEXUS_ENABLE_CUTOVER=1)
endif()
# The shipped library: handover.cpp refuses to compile if it is ever given the test fault seam beside this.
target_compile_definitions(nexus_app_migration PRIVATE NEXUS_MIGRATION_SHIPPED=1)

# The same sources with the cutover built in, for the tests that rehearse it, whatever the option says.
add_library(nexus_app_migration_cutover_on STATIC EXCLUDE_FROM_ALL handover.cpp)
target_include_directories(nexus_app_migration_cutover_on PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# app/common: header-only helpers shared with the bus, broker and drivers (the AI name rule).
target_include_directories(nexus_app_migration_cutover_on PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_migration_cutover_on PUBLIC
    nexus_app_migration_v1
    nexus_core_supervisor
    nexus_core_crypto
    nexus_core_platform
    nexus_app_store
    nexus_app_vault
    nexus_app_bus
)
target_compile_options(nexus_app_migration_cutover_on PRIVATE ${app_migration_warnings})
target_compile_definitions(nexus_app_migration_cutover_on PRIVATE NEXUS_ENABLE_CUTOVER=1)
# The test fault seam (handover_test_seam.h: crash points, trace bugs, v1 unbootable, the dry-run controller, the
# boot-target skip) is compiled into this test library only. PUBLIC: every test that links it sees the same
# HandoverOptions.
target_compile_definitions(nexus_app_migration_cutover_on PUBLIC NEXUS_MIGRATION_TEST_SEAM=1)

# The shipped sources with the cutover built in and no test seam, so HandoverOptions is the shipped one: for
# v2_live_cutover_test (the root CMakeLists.txt), which links it ahead of the engine's nexus_app_migration.
add_library(nexus_app_migration_live STATIC EXCLUDE_FROM_ALL handover.cpp)
target_include_directories(nexus_app_migration_live PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(nexus_app_migration_live PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_migration_live PUBLIC
    nexus_app_migration_v1
    nexus_core_supervisor
    nexus_core_crypto
    nexus_core_platform
    nexus_app_store
    nexus_app_vault
    nexus_app_bus
)
target_compile_options(nexus_app_migration_live PRIVATE ${app_migration_warnings})
target_compile_definitions(nexus_app_migration_live PRIVATE NEXUS_ENABLE_CUTOVER=1)

# The build check (roadmap row 5.5): no library that ships may carry the test fault seam.
foreach(shipped nexus_app_migration)
    foreach(prop COMPILE_DEFINITIONS INTERFACE_COMPILE_DEFINITIONS)
        get_target_property(defs ${shipped} ${prop})
        if(defs AND defs MATCHES "NEXUS_MIGRATION_TEST_SEAM")
            message(FATAL_ERROR "${shipped} is configured with the test fault seam (${prop}: ${defs}); it ships")
        endif()
    endforeach()
endforeach()

# The side-by-side importer (row 5.1): v1's readers and the store's file system boundary, and nothing that runs a
# program or names a service: it does not link the cutover (handover.cpp) and cannot reach a launch unit.
add_library(nexus_app_importer STATIC
    importer.h
    importer.cpp
    importer_kinds.cpp
    importer_roster.cpp
    importer_build.cpp
    importer_house.cpp
    importer_v1_state.h
    importer_v1_state.cpp
    importer_sessions.cpp
    importer_v2_bus.h
    importer_v2_bus.cpp
    importer_bus_messages.cpp
    importer_board.cpp
    importer_timers.cpp
    importer_dashboards.cpp
    importer_duty.cpp
    importer_ended_work.cpp
    importer_own_work.cpp
    importer_credits.cpp
    importer_session_facts.cpp
    importer_ui_layer.cpp
    importer_window.cpp
    importer_server_files.cpp
    importer_driver_launch.cpp
    importer_tool_grants.cpp
    importer_reserve.cpp
    clone_tree.cpp
    importer_homes.cpp
    homes_check.cpp
    importer_memory.cpp
    importer_registry.cpp
    importer_left_behind.cpp
    importer_domain.h
    importer_domain.cpp
    importer_secrets.cpp
    importer_identities.cpp
    importer_gate.h
    importer_gate.cpp
)
target_include_directories(nexus_app_importer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# v2's own record writers (row 5.3): the driver session record and the bus's codec. The shipped session manager, never
# the Mock variant (nexus_app_drivers_mock_on), which nothing linking the importer may link.
target_link_libraries(nexus_app_importer PUBLIC
    nexus_app_migration_v1
    nexus_app_drivers
    nexus_app_bus
    nexus_app_jobs_store
    nexus_app_store
    nexus_core_crypto
    nexus_core_platform
)
target_compile_options(nexus_app_importer PRIVATE ${app_migration_warnings})

include(cmake/app_migration_inputs.cmake)
app_migration_check_link_libraries(nexus_app_migration_v1)
app_migration_check_link_libraries(nexus_app_migration)
app_migration_check_link_libraries(nexus_app_migration_cutover_on)
app_migration_check_link_libraries(nexus_app_migration_live)
app_migration_check_link_libraries(nexus_app_importer)

add_executable(app_migration_probe tests/probe.cpp)
target_link_libraries(app_migration_probe PRIVATE nexus_app_migration)
target_compile_options(app_migration_probe PRIVATE ${app_migration_warnings})
if(NOT APP_MIGRATION_FUZZ AND NOT WIN32)
    app_migration_add_inputs_check(app_migration_probe)
endif()

if(APP_MIGRATION_TESTS OR APP_MIGRATION_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(APP_MIGRATION_MODELS)
    add_subdirectory(models)
endif()
if(APP_MIGRATION_FUZZ)
    add_subdirectory(fuzz)
endif()
