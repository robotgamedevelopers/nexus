# PORTS row 14 (v1 #1005) v1-parity acceptance test: drives app/drivers (DriverSessionManager) with the fixture in
# tests/fixtures/v1-parity/row-14. Not wired into the build yet: add_subdirectory(tests/behaviour/v1-parity/row-14)
# from a scope where nexus_app_drivers exists (app/ with APP_DRIVERS_TESTS); see the fixture README.
# Expected red on v2 at 2542e007f (the README names the checks).
add_executable(v1_parity_row14_test row14_test.cpp)
target_link_libraries(v1_parity_row14_test PRIVATE nexus_app_drivers)
target_compile_definitions(v1_parity_row14_test PRIVATE
    ROW14_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-14/cases.txt")
add_test(NAME v1_parity_row14 COMMAND v1_parity_row14_test)
set_tests_properties(v1_parity_row14 PROPERTIES LABELS "v1-parity;acceptance;v1-parity-expected-fail" TIMEOUT 60)
