# Engine -> Game Declarative UI Kit (app/ui_kit), linked with A13 Starlark (app/starlark),
# zero Prax, AppKit, Metal, OpenGL, Vulkan, Wayland, or Core window dependency.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_ui_kit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(ui_kit_tests_default OFF)
else()
    set(ui_kit_tests_default ON)
endif()

option(APP_UI_KIT_TESTS "Build and register app/ui_kit tests and benchmarks" ${ui_kit_tests_default})
option(APP_UI_KIT_MODELS "Register app/ui_kit TLA+ model and trace checks" OFF)
option(APP_UI_KIT_SANITIZED "Allow ASan/UBSan/TSan runtime DSOs in probe check" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a TLC check" OFF)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(ui_kit_warnings /W4 /WX /utf-8 -Wconversion -Wswitch-enum -Wno-unused-command-line-argument)
    else()
        set(ui_kit_warnings /W4 /WX /permissive- /utf-8 /w44062)
    endif()
else()
    set(ui_kit_warnings -Wall -Wextra -Wpedantic -Wconversion -Wswitch-enum -Werror)
endif()

if(NOT TARGET nexus_app_starlark)
    set(NEXUS_STARLARK_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_STARLARK_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../starlark" "${CMAKE_CURRENT_BINARY_DIR}/starlark_build")
endif()

add_library(nexus_ui_kit STATIC
    ui_arena.cpp
    ui_reconciler.cpp
    ui_panel_runtime.cpp
    ui_test_harness.cpp
)
target_include_directories(nexus_ui_kit PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nexus_ui_kit PUBLIC nexus_app_starlark)
target_compile_options(nexus_ui_kit PRIVATE ${ui_kit_warnings})

add_executable(nexus_ui_kit_probe tests/probe.cpp)
target_link_libraries(nexus_ui_kit_probe PRIVATE nexus_ui_kit)
target_compile_options(nexus_ui_kit_probe PRIVATE ${ui_kit_warnings})

include("${CMAKE_CURRENT_LIST_DIR}/cmake/ui_kit_inputs.cmake")
ui_kit_add_inputs_check(nexus_ui_kit_probe)

if(APP_UI_KIT_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(APP_UI_KIT_MODELS)
    enable_testing()
    add_subdirectory(models)
endif()
