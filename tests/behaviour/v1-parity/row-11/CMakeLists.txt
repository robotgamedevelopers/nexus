# v1 parity, PORTS row 11: Grok "Internal error" on used-up billing is out of credits.
# Not yet wired: add `add_subdirectory(tests/behaviour/v1-parity/row-11)` after app/ is configured (target
# nexus_app_drivers must exist). Expected to fail on v2 at 2542e007f (7 of 14 cases); see the test's header.
add_executable(v1_parity_row11_test grok_billing_refusal_test.cpp)
target_link_libraries(v1_parity_row11_test PRIVATE nexus_app_drivers)
target_compile_definitions(v1_parity_row11_test PRIVATE
    V1_PARITY_ROW11_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-11")
add_test(NAME v1_parity_row11 COMMAND v1_parity_row11_test)
set_tests_properties(v1_parity_row11 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail" TIMEOUT 30)
