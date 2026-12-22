# v1 parity acceptance test, PORTS row 29 (v1 PR #968): per-session wakes and the notification's click.
# Standalone: cmake -S tests/behaviour/v1-parity/row-29 -B <build> && cmake --build <build> && ctest --test-dir <build>
# Not wired into the top-level build (one writer per path); app/bus builds standalone, so this pulls only it in.
cmake_minimum_required(VERSION 3.20)
project(nexus_v1_parity_row_29 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
enable_testing()

set(row29_root ${CMAKE_CURRENT_SOURCE_DIR}/../../../..)
if(NOT TARGET nexus_app_bus)
    set(NEXUS_APP_BUS_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${row29_root}/app/bus app_bus_build EXCLUDE_FROM_ALL)
endif()

add_executable(v1_parity_row_29 row29_test.cpp)
target_link_libraries(v1_parity_row_29 PRIVATE nexus_app_bus)
target_include_directories(v1_parity_row_29 PRIVATE ${row29_root}/app/bus)
add_test(NAME v1_parity_row_29
         COMMAND v1_parity_row_29 ${row29_root}/tests/fixtures/v1-parity/row-29)
set_tests_properties(v1_parity_row_29 PROPERTIES LABELS "v1-parity;v1-parity-expected-fail" TIMEOUT 60)
