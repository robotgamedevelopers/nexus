# v1 parity, PORTS row 68 (v1 #1861): a wall root through a link holds nothing; the floor after resolution.
# Builds on its own (cmake -S tests/behaviour/v1-parity/row-68 -B <dir>) against app/wall, or as a subdirectory of a
# tree that already has the nexus_app_wall target. Expected to fail on v2 today: see the fixture's README.md.
cmake_minimum_required(VERSION 3.20)
project(nexus_v1_parity_row_68 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(row68_repo "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
if(NOT TARGET nexus_app_wall)
    set(NEXUS_WALL_TESTS OFF CACHE BOOL "app/wall's own tests are not this test's" FORCE)
    add_subdirectory("${row68_repo}/app/wall" "${CMAKE_CURRENT_BINARY_DIR}/app_wall")
endif()

add_executable(v1_parity_row_68 wall_link_root_test.cpp)
target_link_libraries(v1_parity_row_68 PRIVATE nexus_app_wall)
target_compile_definitions(v1_parity_row_68 PRIVATE
    ROW68_FIXTURE_DIR="${row68_repo}/tests/fixtures/v1-parity/row-68")
if(NOT MSVC)
    target_compile_options(v1_parity_row_68 PRIVATE -Wall -Wextra -Wpedantic -Werror -Wconversion)
endif()

enable_testing()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/v1_parity_row_68")
add_test(NAME v1_parity_row_68 COMMAND v1_parity_row_68
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/v1_parity_row_68")
set_tests_properties(v1_parity_row_68 PROPERTIES TIMEOUT 60 LABELS "v1-parity;wall;v1-parity-expected-fail")
