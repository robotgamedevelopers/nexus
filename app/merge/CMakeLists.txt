# /merge and /close all for nexus v2 (docs/merge.md): the pure part ported from v1 (merge.h) and the coordinator over
# the A2 store and a host the engine gives it (coordinator.h). Standalone, fast-building C++17, linking only app/store.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_merge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(APP_MERGE_TESTS "Build and register app/merge unit tests" ${tests_default})
option(APP_MERGE_MODELS "Register app/merge TLA+ model checks (requires java and TLA2TOOLS_JAR)" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on TLA+ checks" OFF)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(app_merge_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_merge_warnings /W4 /WX /permissive- /utf-8 /w44061 /w44062)
    endif()
else()
    set(app_merge_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)
endif()

if(NOT TARGET nexus_app_store)
    set(APP_STORE_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../store" "${CMAKE_CURRENT_BINARY_DIR}/store" EXCLUDE_FROM_ALL)
endif()

add_library(nexus_app_merge STATIC
    merge.h
    merge.cpp
    coordinator.h
    coordinator.cpp)
target_include_directories(nexus_app_merge PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nexus_app_merge PUBLIC nexus_app_store)
target_compile_options(nexus_app_merge PRIVATE ${app_merge_warnings})

if(APP_MERGE_TESTS)
    enable_testing()
    add_executable(app_merge_test tests/merge_test.cpp)
    target_link_libraries(app_merge_test PRIVATE nexus_app_merge)
    target_compile_options(app_merge_test PRIVATE ${app_merge_warnings})
    add_test(NAME app_merge_unit COMMAND app_merge_test)
    set_tests_properties(app_merge_unit PROPERTIES LABELS unit TIMEOUT 60)
    # Negative control: a stop that does nothing archives a busy source at work, and the test must say so.
    add_test(NAME app_merge_faulty_nostop COMMAND app_merge_test --faulty-nostop)
    set_tests_properties(app_merge_faulty_nostop PROPERTIES LABELS unit TIMEOUT 60)
endif()

# The v1-parity seam (tests/behaviour/v1-parity/merge/merge_parity_adapter.h), when built in a tree with v2's broker:
# the fixture's test links nexus_merge_parity_adapter when the target exists.
if(TARGET nexus_app_broker AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/behaviour/v1-parity/merge/merge_parity_adapter.h")
    add_library(nexus_merge_parity_adapter STATIC parity/merge_parity_adapter.cpp)
    target_include_directories(nexus_merge_parity_adapter PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
    target_link_libraries(nexus_merge_parity_adapter PUBLIC nexus_app_merge nexus_app_broker)
    target_compile_definitions(nexus_merge_parity_adapter PRIVATE NEXUS_V2_MERGE_PARITY_ADAPTER=1)
    target_compile_options(nexus_merge_parity_adapter PRIVATE ${app_merge_warnings})
endif()

if(APP_MERGE_MODELS)
    enable_testing()
    add_subdirectory(models)
endif()
