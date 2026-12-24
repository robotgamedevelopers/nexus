# Engine Layer A9: Native Durable Bus (standalone fast-building C++17 subtree).
cmake_minimum_required(VERSION 3.20)
project(nexus_app_bus LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(NEXUS_APP_BUS_TESTS "Build and register app/bus unit tests and walks" ${tests_default})
option(NEXUS_APP_BUS_MODELS "Register app/bus TLA+ model and trace checks" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on TLA+ checks" OFF)
option(NEXUS_APP_BUS_FUZZ "Build app/bus LibFuzzer target under fuzz/" OFF)
if(NEXUS_APP_BUS_FUZZ)
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(app_bus_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_bus_warnings /W4 /WX /permissive- /utf-8 /we4061 /we4062)
    endif()
else()
    set(app_bus_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

add_library(nexus_app_bus STATIC
    types.h
    traits.h
    addressing.h
    presence.h
    scheduler.h
    prune.h
    bus.h
    bridge.h
    nova_bus.h
    hook_frame.h
    bus_hooks.h
    bus_grants.h
    codec.cpp
    scanner.cpp
    addressing.cpp
    presence.cpp
    scheduler.cpp
    prune.cpp
    bus.cpp
    friends.cpp
    bridge.cpp
    nova_bus.cpp
    hook_frame.cpp
    bus_hooks.cpp
    bus_grants.cpp
)
target_include_directories(nexus_app_bus PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# app/common: header-only helpers shared with the broker and drivers (the AI name rule).
target_include_directories(nexus_app_bus PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nexus_app_bus PRIVATE ${app_bus_warnings})

find_package(Threads REQUIRED)
target_link_libraries(nexus_app_bus PUBLIC Threads::Threads)

if(NEXUS_APP_BUS_TESTS OR NEXUS_APP_BUS_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_APP_BUS_MODELS)
    add_subdirectory(models)
endif()
if(NEXUS_APP_BUS_FUZZ)
    add_subdirectory(fuzz)
endif()
