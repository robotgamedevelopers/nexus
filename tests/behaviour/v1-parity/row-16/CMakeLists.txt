# v1-parity acceptance, PORTS row 16. Not wired into the top-level build (one writer per path): add
# `add_subdirectory(tests/behaviour/v1-parity/row-16)` beside the app targets to run it. Expected to fail on v2 today.
add_executable(v1_parity_row16_test row16_linux_wall_test.cpp)
target_link_libraries(v1_parity_row16_test PRIVATE nexus_app_drivers)
add_test(NAME v1_parity_row16 COMMAND v1_parity_row16_test
         ${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-16/cases.json)
set_tests_properties(v1_parity_row16 PROPERTIES LABELS "v1-parity;unit;v1-parity-expected-fail" TIMEOUT 60)
