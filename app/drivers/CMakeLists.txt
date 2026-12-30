# Engine Layer A8: Native C++ Drivers & Sessions (docs/design/nexus-2-layers.md, "A8 Drivers and sessions").
# Standalone, fast-building C++17 static library linking Engine Layer A2 (app/store):
# zero UI, zero Prax, zero Python, zero Node/TypeScript, zero OpenSSL libcrypto.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_drivers LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(APP_DRIVERS_TESTS "Build and register app/drivers unit and functional tests" ${tests_default})
option(APP_DRIVERS_MODELS "Register app/drivers TLA+ model and trace checks (requires java and TLA2TOOLS_JAR)" OFF)
option(APP_DRIVERS_TLC_UNCAPPED "No ctest TIMEOUT on TLA+ model checks" OFF)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(app_drivers_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_drivers_warnings /W4 /WX /permissive- /utf-8 /w44061 /w44062)
    endif()
else()
    set(app_drivers_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)
endif()

if(NOT TARGET nexus_app_store)
    set(APP_STORE_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../store" "${CMAKE_CURRENT_BINARY_DIR}/store" EXCLUDE_FROM_ALL)
endif()

# core/crypto is the one copy of the hashes and signatures (pq_sign.cpp calls it). Built here when app/drivers is
# configured on its own; the unified build has already added core.
if(NOT TARGET nexus_core_crypto)
    if(NOT DEFINED NEXUS_CORE_TESTS)
        set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../core" "${CMAKE_CURRENT_BINARY_DIR}/core" EXCLUDE_FROM_ALL)
endif()

if(WIN32)
    set(drivers_os_process process_win32.cpp)
else()
    set(drivers_os_process process_posix.cpp)
endif()

# Everything but the session manager, shared by both variants below.
add_library(nexus_app_drivers_base STATIC
    status.h
    json.h
    json.cpp
    protocol.h
    protocol.cpp
    tool_line.h
    tool_line.cpp
    file_edit.h
    file_edit.cpp
    driver_messages.h
    driver_messages.cpp
    fresh_summary.h
    fresh_summary.cpp
    pq_sign.h
    pq_sign.cpp
    meter.h
    meter.cpp
    usage_book.h
    usage_book.cpp
    wall_spec.h
    wall_spec.cpp
    rooms.h
    rooms.cpp
    memory_loader.h
    memory_loader.cpp
    registry_definition.h
    registry_definition.cpp
    startup_text.h
    startup_text.cpp
    fresh_summary.cpp
    codex_images.h
    codex_images.cpp
    claude_child_runs.h
    claude_child_runs.cpp
    child_rows.h
    child_rows.cpp
    adapters.h
    adapters.cpp
    harness_name.h
    harness_name.cpp
    claude_title.cpp
    harness_own_turn.cpp
    grok_own_turn.cpp
    image_fit.h
    image_fit.cpp
    png_scale.h
    png_scale.cpp
    harness_wake.h
    harness_wake.cpp
    codex_agents.h
    codex_agents.cpp
    hook_calls.h
    hook_calls.cpp
    ended_work.h
    ended_work.cpp
    agent_requests.h
    agent_requests.cpp
    login_words.h
    login_words.cpp
    credits.h
    credits.cpp
    bus_given.h
    bus_given.cpp
    harness_update.h
    harness_update.cpp
    vendor_update.h
    vendor_update.cpp
    claude_renewal.h
    claude_renewal.cpp
    grok_batch.h
    grok_batch.cpp
    grok_billing.cpp
    agy_reply.h
    agy_reply.cpp
    provider_refusal.h
    provider_refusal.cpp
    reset_words.h
    reset_words.cpp
    muse_spawns.h
    muse_spawns.cpp
    muse_boot.h
    muse_boot.cpp
    tool_link.h
    tool_link.cpp
    muse_resume_read.h
    muse_resume_read.cpp
    child_process.h
    process_group.h
    process_mock.cpp
    ${drivers_os_process}
)
target_include_directories(nexus_app_drivers_base PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(nexus_app_drivers_base PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_drivers_base PUBLIC nexus_app_store nexus_core_crypto nexus_core_platform)
target_compile_options(nexus_app_drivers_base PRIVATE ${app_drivers_warnings})

add_library(nexus_app_drivers STATIC sessions.h sessions.cpp prompt_images.cpp restart.cpp admin_mend.cpp start_gate.cpp model_catalog.cpp session_goal.cpp goal_command.cpp take_queue.cpp session_settings.cpp session_account.cpp grok_batches.h grok_batches.cpp limit_moves.cpp muse_host.cpp session_record.h session_record.cpp transcript_list.h driver_jobs.cpp recovery.h recovery.cpp stderr_tail.h stderr_tail.cpp turn_end_undo.h sign_in.cpp usage_look.cpp upgrade_drain.h upgrade_drain.cpp muse_stuck_line.cpp)
target_link_libraries(nexus_app_drivers PUBLIC nexus_app_drivers_base)
target_compile_options(nexus_app_drivers PRIVATE ${app_drivers_warnings})

# The session manager again with the Mock harness allowed for non-admin sessions, for the tests that drive a Mock
# driver. A Mock driver is never walled, so the library as shipped (nexus_app_drivers) refuses to start one for
# anyone but the admin seat; only targets that link this variant get NEXUS_DRIVERS_MOCK_HARNESS=1. Nothing at run
# time, and nothing a session's config or store record carries, can switch it on. Never link both variants.
add_library(nexus_app_drivers_mock_on STATIC EXCLUDE_FROM_ALL sessions.h sessions.cpp prompt_images.cpp restart.cpp admin_mend.cpp start_gate.cpp model_catalog.cpp session_goal.cpp goal_command.cpp take_queue.cpp session_settings.cpp session_account.cpp grok_batches.h grok_batches.cpp limit_moves.cpp muse_host.cpp session_record.h session_record.cpp transcript_list.h driver_jobs.cpp recovery.h recovery.cpp stderr_tail.h stderr_tail.cpp turn_end_undo.h sign_in.cpp usage_look.cpp upgrade_drain.h upgrade_drain.cpp muse_stuck_line.cpp)
target_link_libraries(nexus_app_drivers_mock_on PUBLIC nexus_app_drivers_base)
target_compile_options(nexus_app_drivers_mock_on PRIVATE ${app_drivers_warnings})
target_compile_definitions(nexus_app_drivers_mock_on PRIVATE NEXUS_DRIVERS_MOCK_HARNESS=1)

include(cmake/app_drivers_inputs.cmake)
app_drivers_check_sources("${CMAKE_CURRENT_SOURCE_DIR}")
app_drivers_check_link_libraries(nexus_app_drivers_base)
app_drivers_check_link_libraries(nexus_app_drivers)
app_drivers_check_link_libraries(nexus_app_drivers_mock_on)

add_executable(app_drivers_probe tests/probe.cpp)
target_link_libraries(app_drivers_probe PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_probe PRIVATE ${app_drivers_warnings})
app_drivers_add_inputs_check(app_drivers_probe)

if(APP_DRIVERS_TESTS OR APP_DRIVERS_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(APP_DRIVERS_MODELS)
    add_subdirectory(models)
endif()
