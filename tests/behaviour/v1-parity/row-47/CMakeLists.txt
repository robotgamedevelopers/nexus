# v1 parity, PORTS row 47 (main PR #1206): one-symbol inline math in the transcript. Standalone, like app/window:
#   cmake -S tests/behaviour/v1-parity/row-47 -B <build> && cmake --build <build> -j4 && ctest --test-dir <build>
# Or from a parent that already has nexus_app_window: add_subdirectory(tests/behaviour/v1-parity/row-47).
cmake_minimum_required(VERSION 3.20)
project(nexus_v1_parity_row_47 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(row47_root ${CMAKE_CURRENT_SOURCE_DIR}/../../../..)
if(NOT TARGET nexus_app_window)
    set(APP_WINDOW_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_WINDOW_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${row47_root}/app/window app_window_build EXCLUDE_FROM_ALL)
endif()

enable_testing()
add_executable(v1_parity_row_47 row47_inline_math_test.cpp)
target_link_libraries(v1_parity_row_47 PRIVATE nexus_app_window)
target_compile_definitions(v1_parity_row_47 PRIVATE
    ROW47_FIXTURE_DIR="${row47_root}/tests/fixtures/v1-parity/row-47")
add_test(NAME v1_parity_row_47 COMMAND v1_parity_row_47)
set_tests_properties(v1_parity_row_47 PROPERTIES LABELS "behaviour;v1-parity" TIMEOUT 60)
