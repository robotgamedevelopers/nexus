# Engine Layer A10: Sync (docs/design/nexus-2-layers.md, "A10 Sync").
# Streams A2 Store snapshots, committed incremental delta batches, idempotent client commands, named blobs,
# and zero-drop Engine swap handover state over Core's named byte channels. Zero UI, zero Prax.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_sync LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(APP_SYNC_TESTS "Build and register app/sync unit and functional tests" ${tests_default})
option(APP_SYNC_MODELS "Register app/sync TLA+ model and trace checks (requires java and TLA2TOOLS_JAR)" OFF)
option(APP_SYNC_TLC_UNCAPPED "No ctest TIMEOUT on TLA+ model checks" OFF)
option(APP_SYNC_FUZZ "Build LibFuzzer targets for app/sync (Clang only)" OFF)

if(MSVC)
    set(app_sync_warnings /W4 /WX /permissive- /utf-8)
else()
    set(app_sync_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

if(NOT TARGET nexus_app_store)
    set(APP_STORE_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../store store_build EXCLUDE_FROM_ALL)
endif()

add_library(nexus_app_sync STATIC
    sync.h
    reply_image_id.h
    prompt_outbox.h
    prompt_outbox.cpp
    session_action.h
    session_action.cpp
    session_cursor.h
    link_heard.h
    link_heard.cpp
    session_cursor.cpp
    window_claims.h
    redial.h
    redial.cpp
    sync_facts.h
    sync_facts.cpp
    session_info.h
    session_info.cpp
    transcript_log.h
    transcript_log.cpp
    transcript_follower.h
    transcript_follower.cpp

    picker_info.h
    picker_info.cpp
    attention.h
    attention.cpp
    attention_record.h
    attention_record.cpp
    ai_info.h
    ai_info.cpp
    ai_readiness.h
    ai_readiness.cpp
    dashboards.h
    dashboards.cpp
    wire.h
    wire.cpp
    server_sync.cpp
    window_sync.cpp
)
target_include_directories(nexus_app_sync PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# app/common: header-only rules shared with the bus and drivers (the stop rule).
target_include_directories(nexus_app_sync PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_sync PUBLIC nexus_app_store)
target_compile_options(nexus_app_sync PRIVATE ${app_sync_warnings})

include(cmake/app_sync_inputs.cmake)
app_sync_check_link_libraries(nexus_app_sync)

add_executable(app_sync_probe tests/probe.cpp)
target_link_libraries(app_sync_probe PRIVATE nexus_app_sync)
target_compile_options(app_sync_probe PRIVATE ${app_sync_warnings})
app_sync_add_inputs_check(app_sync_probe)

if(APP_SYNC_TESTS OR APP_SYNC_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(APP_SYNC_MODELS)
    add_subdirectory(models)
endif()

if(APP_SYNC_FUZZ)
    add_executable(app_sync_wire_fuzz tests/sync_wire_fuzz.cpp)
    target_compile_definitions(app_sync_wire_fuzz PRIVATE NEXUS_LIBFUZZER=1)
    target_compile_options(app_sync_wire_fuzz PRIVATE ${app_sync_warnings} -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
    target_link_options(app_sync_wire_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(app_sync_wire_fuzz PRIVATE nexus_app_sync)

    add_executable(app_sync_cursor_fuzz tests/sync_cursor_fuzz.cpp)
    target_compile_definitions(app_sync_cursor_fuzz PRIVATE NEXUS_LIBFUZZER=1)
    target_compile_options(app_sync_cursor_fuzz PRIVATE ${app_sync_warnings} -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
    target_link_options(app_sync_cursor_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(app_sync_cursor_fuzz PRIVATE nexus_app_sync)
endif()
