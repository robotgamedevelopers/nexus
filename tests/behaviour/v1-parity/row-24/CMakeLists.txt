# v1-parity acceptance, PORTS row 24 (v1.0.66, #1316): an overdue timed message says how late it is and when it
# was set, a lone one included. Drives v2's bus scheduler (app/bus) with tests/fixtures/v1-parity/row-24.
# Standalone: cmake -S tests/behaviour/v1-parity/row-24 -B <dir> && cmake --build <dir> && ctest --test-dir <dir>
# Or from a parent build: add_subdirectory(tests/behaviour/v1-parity/row-24) after app/bus is added.
cmake_minimum_required(VERSION 3.20)
project(nexus_v1_parity_row_24 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(row24_repo "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
if(NOT TARGET nexus_app_bus)
    set(NEXUS_APP_BUS_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${row24_repo}/app/bus ${CMAKE_CURRENT_BINARY_DIR}/app-bus EXCLUDE_FROM_ALL)
endif()

enable_testing()
add_executable(v1_parity_row_24_test row24_overdue_test.cpp)
target_link_libraries(v1_parity_row_24_test PRIVATE nexus_app_bus)
add_test(NAME v1_parity_row_24 COMMAND v1_parity_row_24_test ${row24_repo}/tests/fixtures/v1-parity/row-24)
set_tests_properties(v1_parity_row_24 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail")
