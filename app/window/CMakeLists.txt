# Engine Layer A11: Window Application (docs/design/nexus-2-layers.md, "A11 Window application").
# Prax Shell, Chrome (R238), AI/Terminal Tabs, Transcript/#1098 Image Quote+Copy, Knight Rider (R239),
# 240 Hz Zero-Allocation Widget Arena Renderer, and Desktop Client Lock (v2-sec-nexus-lock).
cmake_minimum_required(VERSION 3.20)
project(nexus_app_window LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(APP_WINDOW_TESTS "Build and register app/window unit, functional, and 240Hz benchmark tests" ${tests_default})
option(APP_WINDOW_MODELS "Register app/window TLA+ model and trace checks (requires java and TLA2TOOLS_JAR)" OFF)
option(APP_WINDOW_TLC_UNCAPPED "No ctest TIMEOUT on TLA+ model checks" OFF)

if(MSVC)
    set(app_window_warnings /W4 /w44061 /w44062 /WX /permissive- /utf-8)
else()
    set(app_window_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)
endif()

if(NOT TARGET nexus_app_sync)
    set(APP_SYNC_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_SYNC_MODELS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../sync sync_build EXCLUDE_FROM_ALL)
endif()

set(APP_WINDOW_BINDINGS_STAR "${CMAKE_CURRENT_SOURCE_DIR}/../../game/views/bindings.star")
if(NOT EXISTS "${APP_WINDOW_BINDINGS_STAR}")
    message(FATAL_ERROR "nexus_app_window requires ${APP_WINDOW_BINDINGS_STAR} (ensure game/views is checked out)")
endif()
set(APP_WINDOW_BINDINGS_HDR "${CMAKE_CURRENT_BINARY_DIR}/generated_bindings_fallback.h")
add_custom_command(
    OUTPUT "${APP_WINDOW_BINDINGS_HDR}"
    COMMAND "${CMAKE_COMMAND}"
        "-DBINDINGS_STAR=${APP_WINDOW_BINDINGS_STAR}"
        "-DOUT_HEADER=${APP_WINDOW_BINDINGS_HDR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_bindings_fallback.cmake"
    DEPENDS "${APP_WINDOW_BINDINGS_STAR}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_bindings_fallback.cmake"
    COMMENT "Generating generated_bindings_fallback.h from game/views/bindings.star"
    VERBATIM
)
add_custom_target(app_window_generated_bindings DEPENDS "${APP_WINDOW_BINDINGS_HDR}")

add_library(nexus_app_window STATIC
    "${APP_WINDOW_BINDINGS_HDR}"
    window.h
    chrome.h
    chrome.cpp
    client_lock.h
    client_lock.cpp
    transcript.h
    transcript.cpp
    secret_dialog.h
    secret_dialog.cpp
    terminal_audio.h
    terminal_audio.cpp
    widget_renderer.h
    widget_renderer.cpp
    window_shell.h
    window_shell.cpp
)
add_dependencies(nexus_app_window app_window_generated_bindings)
target_include_directories(nexus_app_window PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
# app/common: header-only helpers shared with the bus, broker and drivers (the AI name rule).
target_include_directories(nexus_app_window PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_window PUBLIC nexus_app_sync)
target_compile_options(nexus_app_window PRIVATE ${app_window_warnings})

include(cmake/app_window_inputs.cmake)
app_window_check_link_libraries(nexus_app_window)

add_executable(app_window_probe tests/probe.cpp)
target_link_libraries(app_window_probe PRIVATE nexus_app_window)
target_compile_options(app_window_probe PRIVATE ${app_window_warnings})
app_window_add_inputs_check(app_window_probe)

if(APP_WINDOW_TESTS OR APP_WINDOW_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(APP_WINDOW_MODELS)
    add_subdirectory(models)
endif()
