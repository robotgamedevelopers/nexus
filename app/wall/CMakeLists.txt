# nexus engine, layer A5: per-AI & per-child sandbox wall (app/wall/).
# Standalone fast-building C++17 subtree, zero UI, zero compiler extensions, warnings as errors.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_wall LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(wall_tests_default OFF)
else()
    set(wall_tests_default ON)
endif()
option(NEXUS_WALL_TESTS "Build and register app/wall unit and functional tests" ${wall_tests_default})
option(NEXUS_WALL_MODELS "Register app/wall TLA+ model checks (needs java and TLA2TOOLS_JAR)" OFF)

if(MSVC)
    set(wall_warnings /W4 /WX /permissive-)
else()
    set(wall_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

add_library(nexus_app_wall STATIC
    wall.h
    internal.h
    policy.cpp
    darwin.cpp
    linux.cpp
    wall.cpp
)
target_include_directories(nexus_app_wall PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_app_wall PRIVATE ${wall_warnings})

if(NEXUS_WALL_TESTS OR NEXUS_WALL_MODELS)
    enable_testing()
endif()

if(NEXUS_WALL_TESTS)
    add_executable(wall_test tests/wall_test.cpp)
    target_link_libraries(wall_test PRIVATE nexus_app_wall)
    target_include_directories(wall_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(wall_test PRIVATE ${wall_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/wall_test)
    add_test(NAME app_wall_test COMMAND wall_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/wall_test)
    set_tests_properties(app_wall_test PROPERTIES TIMEOUT 120)

    add_executable(wall_walk tests/wall_walk.cpp)
    target_link_libraries(wall_walk PRIVATE nexus_app_wall)
    target_include_directories(wall_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(wall_walk PRIVATE ${wall_warnings})
endif()

if(NEXUS_WALL_MODELS)
    add_subdirectory(models)
endif()
