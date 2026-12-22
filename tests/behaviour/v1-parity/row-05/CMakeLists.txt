# v1 parity acceptance test, PORTS row 5 (#1708, t-fn-toolbox-loud). Include from a tree that already defines the
# app/drivers targets, e.g. after add_subdirectory(app) with APP_DRIVERS_TESTS on:
#   add_subdirectory(${PROJECT_SOURCE_DIR}/tests/behaviour/v1-parity/row-05 v1_parity_row05)
# Expected to fail on v2 today: see tests/fixtures/v1-parity/row-05/README.md.
add_executable(v1_parity_row05_test toolbox_loud_test.cpp)
target_link_libraries(v1_parity_row05_test PRIVATE nexus_app_drivers)
target_compile_features(v1_parity_row05_test PRIVATE cxx_std_17)
target_compile_definitions(v1_parity_row05_test PRIVATE
    ROW05_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-05/cases.json")
add_test(NAME v1_parity_row05 COMMAND v1_parity_row05_test)
set_tests_properties(v1_parity_row05 PROPERTIES LABELS "behaviour;v1-parity;v1-parity-expected-fail" TIMEOUT 60)
