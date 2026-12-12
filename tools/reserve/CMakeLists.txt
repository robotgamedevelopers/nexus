# Folded nexus-reserve (was the Go helper in this directory). Standalone so CI can build just this tool.
cmake_minimum_required(VERSION 3.20)
project(nexus_reserve LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(WIN32)
    message(FATAL_ERROR "nexus-reserve is the POSIX helper; it is not built on Windows")
endif()

enable_testing()

if(MSVC)
    set(reserve_warnings /W4 /WX /permissive- /utf-8)
else()
    set(reserve_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

find_package(Threads REQUIRED)

add_library(nexus_reserve_lib STATIC reserve.cpp run.cpp)
target_include_directories(nexus_reserve_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_reserve_lib PRIVATE ${reserve_warnings})
target_link_libraries(nexus_reserve_lib PUBLIC Threads::Threads)

add_executable(nexus-reserve main.cpp)
target_link_libraries(nexus-reserve PRIVATE nexus_reserve_lib)
target_compile_options(nexus-reserve PRIVATE ${reserve_warnings})
set_target_properties(nexus-reserve PROPERTIES OUTPUT_NAME "nexus-reserve")

if(NOT CMAKE_CROSSCOMPILING)
    add_executable(reserve_test tests/reserve_test.cpp)
    target_link_libraries(reserve_test PRIVATE nexus_reserve_lib)
    target_compile_options(reserve_test PRIVATE ${reserve_warnings})
    add_test(NAME reserve_test COMMAND reserve_test)
    set_tests_properties(reserve_test PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(reserve_functional_test tests/functional_test.cpp)
    target_link_libraries(reserve_functional_test PRIVATE nexus_reserve_lib)
    target_compile_options(reserve_functional_test PRIVATE ${reserve_warnings})
    add_test(NAME reserve_functional_test COMMAND reserve_functional_test)
    set_tests_properties(reserve_functional_test PROPERTIES LABELS functional TIMEOUT 60)
endif()
