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

# The transcript's moving parts that hold no window and know no Prax: the scroller, find's matches, the image menu's
# gesture, what a copy writes. A library of its own, so that the Prax layer (app/window_prax) links it and nothing else.
add_library(nexus_app_window_motion STATIC
    scroll_glide.h
    scroll_glide.cpp
    transcript_find.h
    transcript_find.cpp
    clip_content.h
    clip_content.cpp
    image_menu.h
    prompt_notes.h
    sent_pictures.h
    quote_text.h
    prompt_quotes.h
    pending_dash.h
    prompt_quotes.cpp
    entry_lines.h
    entry_lines.cpp
    transcript_items.h
    transcript_items.cpp
)
# For the types of a transcript's entries alone: nothing of app/sync or the store is linked.
target_include_directories(nexus_app_window_motion PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../sync
    ${CMAKE_CURRENT_SOURCE_DIR}/../store ${CMAKE_CURRENT_SOURCE_DIR}/../../core)
target_include_directories(nexus_app_window_motion PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_app_window_motion PRIVATE ${app_window_warnings})

add_library(nexus_app_window STATIC
    window.h
    chrome.h
    dashboard_page.h
    page_turns.h
    chrome.cpp
    client_lock.h
    client_lock.cpp
    composer.h
    disconnected.h
    disconnected.cpp
    prompt_history.h
    transcript.h
    transcript.cpp
    problem_lines.h
    transcript_control.h
    secret_dialog.h
    secret_dialog.cpp
    sound_events.h
    terminal_audio.h
    terminal_audio.cpp
    prompt_lines.h
    scanner_glow.h
    scanner_strip.h
    scanner_strip.cpp
    session_menu.h
    drop_menu.h
    joined_shape.h
    widget_renderer.h
    widget_renderer.cpp
    window_shell.h
    window_shell.cpp
)
target_include_directories(nexus_app_window PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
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
