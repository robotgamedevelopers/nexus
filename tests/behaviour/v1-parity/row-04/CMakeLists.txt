# v1 parity, PORTS row 4 (#1745): Grok/Muse/Codex/Antigravity terminal throttles end the turn as rate-limit, with no
# automatic recovery. Standalone over app/drivers (nothing outside this directory registers it yet):
#   cmake -S tests/behaviour/v1-parity/row-04 -B build-row04 && cmake --build build-row04 -j4 && ctest --test-dir build-row04
cmake_minimum_required(VERSION 3.20)
project(v1_parity_row_04 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(NEXUS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
if(NOT TARGET nexus_app_drivers)
    set(APP_DRIVERS_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_DRIVERS_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${NEXUS_ROOT}/app/drivers" "${CMAKE_CURRENT_BINARY_DIR}/app_drivers" EXCLUDE_FROM_ALL)
endif()

add_executable(v1_parity_row_04 row04_throttle_test.cpp)
target_link_libraries(v1_parity_row_04 PRIVATE nexus_app_drivers)
target_compile_definitions(v1_parity_row_04 PRIVATE
    ROW04_FIXTURE="${NEXUS_ROOT}/tests/fixtures/v1-parity/row-04/cases.json")

enable_testing()
add_test(NAME v1_parity_row_04 COMMAND v1_parity_row_04)
set_tests_properties(v1_parity_row_04 PROPERTIES LABELS "acceptance;v1-parity;v1-parity-expected-fail" TIMEOUT 60)
