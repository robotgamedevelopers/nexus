# v1 parity, PORTS row 53: config writes refused when committed journal bytes are missing (v1.0.72, #1841 part).
# Fixture: tests/fixtures/v1-parity/row-53 (README cites main 01058c7a's lines).
#
# Standalone:  cmake -S tests/behaviour/v1-parity/row-53 -B build/row-53 && cmake --build build/row-53 -j4 &&
#              ctest --test-dir build/row-53 --output-on-failure
# In the tree: add_subdirectory(tests/behaviour/v1-parity/row-53) after add_subdirectory(app).
#
# Expected to fail on v2 today (four damage cases): label v1-parity keeps it out of per-commit runs until the port
# lands; ctest -L v1-parity runs it.
cmake_minimum_required(VERSION 3.20)
project(nexus_v1_parity_row_53 LANGUAGES CXX)

set(row53_repo ${CMAKE_CURRENT_SOURCE_DIR}/../../../..)
if(NOT TARGET nexus_app_store)
    set(APP_STORE_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${row53_repo}/app/store ${CMAKE_CURRENT_BINARY_DIR}/app_store EXCLUDE_FROM_ALL)
endif()

enable_testing()
add_executable(v1_parity_row_53 row53_journal_committed_bytes_test.cpp)
target_compile_features(v1_parity_row_53 PRIVATE cxx_std_17)
target_link_libraries(v1_parity_row_53 PRIVATE nexus_app_store)
if(MSVC)
    target_compile_options(v1_parity_row_53 PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_row_53 PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME v1_parity_row_53
    COMMAND v1_parity_row_53 ${row53_repo}/tests/fixtures/v1-parity/row-53/cases.tsv)
set_tests_properties(v1_parity_row_53 PROPERTIES LABELS v1-parity TIMEOUT 60)
