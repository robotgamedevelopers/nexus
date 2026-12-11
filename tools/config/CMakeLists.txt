# Folded nexus-config (was the Go helper in this directory). Standalone so CI can build just this tool.
cmake_minimum_required(VERSION 3.20)
project(nexus_config LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(WIN32)
    message(FATAL_ERROR "nexus-config is the POSIX helper; it is not built on Windows")
endif()

enable_testing()

set(config_warnings -Wall -Wextra -Wpedantic -Werror)

add_library(nexus_config_lib STATIC
    json.cpp
    sha256.cpp
    capabilities.cpp
    schema_sql.cpp
    rows.cpp
    local.cpp
    inventory.cpp
    guard.cpp
    fleet_job.cpp
    cli.cpp)
target_include_directories(nexus_config_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_config_lib PRIVATE ${config_warnings})

add_executable(nexus-config main.cpp)
target_link_libraries(nexus-config PRIVATE nexus_config_lib)
target_compile_options(nexus-config PRIVATE ${config_warnings})
set_target_properties(nexus-config PROPERTIES OUTPUT_NAME "nexus-config")

if(NOT CMAKE_CROSSCOMPILING)
    add_executable(config_test tests/config_test.cpp)
    target_link_libraries(config_test PRIVATE nexus_config_lib)
    target_compile_options(config_test PRIVATE ${config_warnings})
    add_test(NAME config_test COMMAND config_test)
    set_tests_properties(config_test PROPERTIES LABELS unit TIMEOUT 60)
endif()
