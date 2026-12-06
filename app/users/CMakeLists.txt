# nexus engine, layer A4: per-AI Unix users (app/users/).
# Standalone fast-building C++17 subtree, zero UI, zero compiler extensions, warnings as errors.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_users LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(users_tests_default OFF)
else()
    set(users_tests_default ON)
endif()
option(NEXUS_USERS_TESTS "Build and register app/users unit and functional tests" ${users_tests_default})
option(NEXUS_USERS_MODELS "Register app/users TLA+ model checks (needs java and TLA2TOOLS_JAR)" OFF)

if(MSVC)
    set(users_warnings /W4 /WX /permissive-)
else()
    set(users_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

if(NOT TARGET nexus_app_wall)
    set(NEXUS_WALL_TESTS OFF)
    set(NEXUS_WALL_MODELS OFF)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../wall ${CMAKE_CURRENT_BINARY_DIR}/wall_dep EXCLUDE_FROM_ALL)
endif()

add_library(nexus_app_users STATIC
    users.h
    internal.h
    policy.cpp
    backend.cpp
)
target_include_directories(nexus_app_users PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nexus_app_users PUBLIC nexus_app_wall)
target_compile_options(nexus_app_users PRIVATE ${users_warnings})

if(NEXUS_USERS_TESTS OR NEXUS_USERS_MODELS)
    enable_testing()
endif()

if(NEXUS_USERS_TESTS)
    add_executable(users_test tests/users_test.cpp)
    target_link_libraries(users_test PRIVATE nexus_app_users)
    target_include_directories(users_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(users_test PRIVATE ${users_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/users_test)
    add_test(NAME app_users_test COMMAND users_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/users_test)
    set_tests_properties(app_users_test PROPERTIES TIMEOUT 120)

    add_executable(users_walk tests/users_walk.cpp)
    target_link_libraries(users_walk PRIVATE nexus_app_users)
    target_include_directories(users_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(users_walk PRIVATE ${users_warnings})
endif()

if(NEXUS_USERS_MODELS)
    add_subdirectory(models)
endif()
