# v1 parity, PORTS row 9 (#2052): a turn the driver's own code fails is said as its exception.
# Not wired into the build yet (that line lives outside this path); to wire it, in app/drivers/tests/CMakeLists.txt
# inside if(APP_DRIVERS_TESTS):
#   add_subdirectory(${CMAKE_SOURCE_DIR}/../tests/behaviour/v1-parity/row-09 v1_parity_row_09)
# (or the equivalent path from wherever v1-parity tests are gathered). Expected to FAIL on v2 until the port lands;
# its label lets CI keep it out of the gating set meanwhile.

add_executable(v1_parity_row_09_test row09_driver_failure_said_test.cpp)
target_link_libraries(v1_parity_row_09_test PRIVATE nexus_app_drivers)
target_compile_features(v1_parity_row_09_test PRIVATE cxx_std_17)
target_compile_definitions(v1_parity_row_09_test PRIVATE
    ROW09_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-09")

add_test(NAME v1_parity_row_09 COMMAND v1_parity_row_09_test)
set_tests_properties(v1_parity_row_09 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail" TIMEOUT 60)
