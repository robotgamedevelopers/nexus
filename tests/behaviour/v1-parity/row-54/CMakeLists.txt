# PORTS row 54 v1-parity acceptance test: standalone (cmake -S tests/behaviour/v1-parity/row-54 -B <dir>) or added
# from a parent that already has nexus_app_jobs. Not wired into the root build: it fails on v2 until the port lands.
cmake_minimum_required(VERSION 3.20)
project(nexus_v1_parity_row54 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(row54_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
if(NOT TARGET nexus_app_jobs)
    set(NEXUS_APP_JOBS_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${row54_root}/app/jobs" "${CMAKE_CURRENT_BINARY_DIR}/jobs" EXCLUDE_FROM_ALL)
endif()

enable_testing()
add_executable(v1_parity_row54 row54_test.cpp)
target_link_libraries(v1_parity_row54 PRIVATE nexus_app_jobs)
target_include_directories(v1_parity_row54 PRIVATE "${row54_root}/core/tests" "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(v1_parity_row54 PRIVATE
    ROW54_FIXTURE_DIR="${row54_root}/tests/fixtures/v1-parity/row-54")
if(NOT MSVC)
    target_compile_options(v1_parity_row54 PRIVATE -Wall -Wextra -Wpedantic -Werror -Wconversion)
endif()
add_test(NAME v1_parity_row54 COMMAND v1_parity_row54)
set_tests_properties(v1_parity_row54 PROPERTIES LABELS "v1-parity;v1-parity-expected-fail" TIMEOUT 30)
