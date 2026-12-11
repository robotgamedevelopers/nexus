# Standalone C++17 tools/capabilities library and unit tests.
cmake_minimum_required(VERSION 3.20)
project(nexus_capabilities LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(WIN32)
    message(FATAL_ERROR "tools/capabilities is POSIX-only; it is not built on Windows")
endif()

enable_testing()

if(MSVC)
    set(cap_warnings /W4 /WX /permissive- /utf-8)
else()
    set(cap_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

add_library(nexus_capabilities STATIC
    cpp/json_mini.cpp
    cpp/grants.cpp
    cpp/hints.cpp
    cpp/registry.cpp)
target_include_directories(nexus_capabilities PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/cpp)
target_compile_options(nexus_capabilities PRIVATE ${cap_warnings})

if(NOT CMAKE_CROSSCOMPILING)
    add_executable(capabilities_test cpp/tests/capabilities_test.cpp)
    target_link_libraries(capabilities_test PRIVATE nexus_capabilities)
    target_compile_options(capabilities_test PRIVATE ${cap_warnings})
    target_compile_definitions(capabilities_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../..")
    add_test(NAME capabilities_test COMMAND capabilities_test)
    set_tests_properties(capabilities_test PROPERTIES LABELS unit TIMEOUT 30)
endif()
