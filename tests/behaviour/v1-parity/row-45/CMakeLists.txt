# v1 parity, PORTS row 45 (PR #987): a broken session is red at once, the recovery owed underneath.
# Not yet wired into the build: add `add_subdirectory(tests/behaviour/v1-parity/row-45)` beside tests/sync in the root
# CMakeLists.txt (needs the nexus_app_sync target, i.e. the app/ tree configured).
add_executable(v1_parity_row45 row45_broken_red_test.cpp)
target_link_libraries(v1_parity_row45 PRIVATE nexus_app_sync)
set(row45_fixture ${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-45)
target_compile_definitions(v1_parity_row45 PRIVATE NEXUS_ROW45_FIXTURE_DIR="${row45_fixture}")
add_test(NAME v1_parity_row45 COMMAND v1_parity_row45 ${row45_fixture})
set_tests_properties(v1_parity_row45 PROPERTIES LABELS "unit;v1-parity;v1-parity-expected-fail" TIMEOUT 60)
