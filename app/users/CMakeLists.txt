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
option(NEXUS_USERS_FUZZ "Build LibFuzzer targets for app/users (Clang only)" OFF)

if(MSVC)
    set(users_warnings /W4 /WX /permissive-)
else()
    set(users_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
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

    add_executable(app_users_adversarial_test tests/users_adversarial_test.cpp)
    target_link_libraries(app_users_adversarial_test PRIVATE nexus_app_users)
    target_include_directories(app_users_adversarial_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(app_users_adversarial_test PRIVATE ${users_warnings})
    add_test(NAME app_users_adversarial_test COMMAND app_users_adversarial_test)
    set_tests_properties(app_users_adversarial_test PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(users_walk tests/users_walk.cpp)
    target_link_libraries(users_walk PRIVATE nexus_app_users)
    target_include_directories(users_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(users_walk PRIVATE ${users_warnings})

    add_executable(users_dst_test tests/users_dst_test.cpp)
    target_link_libraries(users_dst_test PRIVATE nexus_app_users)
    target_include_directories(users_dst_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(users_dst_test PRIVATE ${users_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/users_dst_test)
    add_test(NAME app_users_dst COMMAND users_dst_test --seeds 10000 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/users_dst_test)
    set_tests_properties(app_users_dst PROPERTIES TIMEOUT 60)

    add_executable(users_fuzz_smoke tests/users_fuzz.cpp)
    target_link_libraries(users_fuzz_smoke PRIVATE nexus_app_users)
    target_include_directories(users_fuzz_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(users_fuzz_smoke PRIVATE ${users_warnings})
    add_test(NAME app_users_fuzz_smoke COMMAND users_fuzz_smoke)
    set_tests_properties(app_users_fuzz_smoke PROPERTIES TIMEOUT 60)

    add_executable(users_bench tests/users_bench.cpp)
    target_link_libraries(users_bench PRIVATE nexus_app_users)
    target_include_directories(users_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(users_bench PRIVATE ${users_warnings})
    add_test(NAME app_users_bench COMMAND users_bench --iters 200000)
    set_tests_properties(app_users_bench PROPERTIES TIMEOUT 60)
endif()

if(NEXUS_USERS_FUZZ)
    add_executable(users_fuzz tests/users_fuzz.cpp)
    target_compile_definitions(users_fuzz PRIVATE NEXUS_LIBFUZZER=1)
    target_compile_options(users_fuzz PRIVATE ${users_warnings} -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
    target_link_options(users_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(users_fuzz PRIVATE nexus_app_users)
endif()

if(NEXUS_USERS_MODELS)
    add_subdirectory(models)
endif()
