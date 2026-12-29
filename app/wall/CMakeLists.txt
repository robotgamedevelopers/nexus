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
option(NEXUS_WALL_FUZZ "Build LibFuzzer targets for app/wall (Clang only)" OFF)

if(MSVC)
    set(wall_warnings /W4 /WX /permissive-)
else()
    set(wall_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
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

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(nexus-wall-exec wall_exec_main.cpp)
    target_link_libraries(nexus-wall-exec PRIVATE nexus_app_wall)
    target_compile_options(nexus-wall-exec PRIVATE ${wall_warnings})
    if(CMAKE_PROJECT_NAME STREQUAL "nexus_v2")
        set_target_properties(nexus-wall-exec PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    endif()
endif()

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
    # nexus_dirs_gen.h and the other copies are what policy/wall_floor.txt says, where the whole tree is checked out.
    set(wall_floor_gen "${CMAKE_CURRENT_SOURCE_DIR}/../../policy/wall_floor_gen.py")
    find_program(NEXUS_WALL_PYTHON3 python3)
    if(NEXUS_WALL_PYTHON3 AND EXISTS "${wall_floor_gen}" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/policy/wall.star")
        add_test(NAME app_wall_floor_copies_test COMMAND ${NEXUS_WALL_PYTHON3} -I "${wall_floor_gen}" --check)
        set_tests_properties(app_wall_floor_copies_test PROPERTIES LABELS unit TIMEOUT 30)
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        add_library(wall_map_fixture SHARED tests/wall_map_fixture.cpp)
        target_compile_options(wall_map_fixture PRIVATE ${wall_warnings})
        add_dependencies(wall_test wall_map_fixture)
        add_test(NAME app_wall_darwin_executable_mapping_test
                 COMMAND wall_test --darwin-executable-mapping $<TARGET_FILE:wall_map_fixture>
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/wall_test)
        set_tests_properties(app_wall_darwin_executable_mapping_test PROPERTIES LABELS functional TIMEOUT 30)
    endif()

    add_executable(wall_walk tests/wall_walk.cpp)
    target_link_libraries(wall_walk PRIVATE nexus_app_wall)
    target_include_directories(wall_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(wall_walk PRIVATE ${wall_warnings})

    add_executable(wall_dst_test tests/wall_dst_test.cpp)
    target_link_libraries(wall_dst_test PRIVATE nexus_app_wall)
    target_include_directories(wall_dst_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(wall_dst_test PRIVATE ${wall_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/wall_dst_test)
    add_test(NAME app_wall_dst COMMAND wall_dst_test --seeds 10000 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/wall_dst_test)
    set_tests_properties(app_wall_dst PROPERTIES TIMEOUT 60)

    add_executable(wall_fuzz_smoke tests/wall_fuzz.cpp)
    target_link_libraries(wall_fuzz_smoke PRIVATE nexus_app_wall)
    target_include_directories(wall_fuzz_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(wall_fuzz_smoke PRIVATE ${wall_warnings})
    add_test(NAME app_wall_fuzz_smoke COMMAND wall_fuzz_smoke)
    set_tests_properties(app_wall_fuzz_smoke PROPERTIES TIMEOUT 60)
endif()

if(NEXUS_WALL_FUZZ)
    add_executable(wall_fuzz tests/wall_fuzz.cpp)
    target_compile_definitions(wall_fuzz PRIVATE NEXUS_LIBFUZZER=1)
    target_compile_options(wall_fuzz PRIVATE ${wall_warnings} -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
    target_link_options(wall_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(wall_fuzz PRIVATE nexus_app_wall)
endif()

if(NEXUS_WALL_MODELS)
    add_subdirectory(models)
endif()
