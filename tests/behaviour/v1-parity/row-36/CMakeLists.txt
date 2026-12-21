# v1-parity acceptance, PORTS row 36: prompt and transcript (paste as quote, a lone link plain, person headings as the
# prompt drew them, nothing under the knight rider bar, the locked table for "/" lines, the idle nudge, an opaque
# overlay). Fixtures: tests/fixtures/v1-parity/row-36/. Expected red on v2 today where the port has not landed (README).
# Builds on its own (cmake -S tests/behaviour/v1-parity/row-36) or under the top level once it adds this directory.
cmake_minimum_required(VERSION 3.20)
project(v1_parity_row_36 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(v1_parity_repo "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)

if(NOT TARGET nexus_app_window)
    set(APP_WINDOW_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_WINDOW_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${v1_parity_repo}/app/window app_window_build EXCLUDE_FROM_ALL)
endif()

add_executable(v1_parity_row_36_test row36_test.cpp)
target_link_libraries(v1_parity_row_36_test PRIVATE nexus_app_window)
target_compile_definitions(v1_parity_row_36_test PRIVATE
    V1_PARITY_FIXTURES="${v1_parity_repo}/tests/fixtures/v1-parity/row-36"
    NEXUS_SOURCE_DIR="${v1_parity_repo}")
if(MSVC)
    target_compile_options(v1_parity_row_36_test PRIVATE /W4 /utf-8)
else()
    target_compile_options(v1_parity_row_36_test PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME v1_parity_row_36 COMMAND v1_parity_row_36_test)
set_tests_properties(v1_parity_row_36 PROPERTIES LABELS "behaviour;v1-parity" TIMEOUT 60)

add_executable(v1_parity_held_render_test held_render_test.cpp)
target_link_libraries(v1_parity_held_render_test PRIVATE nexus_app_window)
add_test(NAME v1_parity_held_render COMMAND v1_parity_held_render_test)
set_tests_properties(v1_parity_held_render PROPERTIES LABELS "behaviour;v1-parity" TIMEOUT 60)
