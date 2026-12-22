# v1-parity row 2 (PR #1773). Not wired into the build yet: add `add_subdirectory(tests/behaviour/v1-parity/row-02)`
# where nexus_app_drivers is defined (after app/drivers), or include it from a tests/behaviour aggregator.
add_executable(v1_parity_row02_test row02_antigravity_mcp_ask_test.cpp)
target_link_libraries(v1_parity_row02_test PRIVATE nexus_app_drivers_base)
target_compile_definitions(v1_parity_row02_test PRIVATE
    ROW02_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-02")
add_test(NAME v1_parity_row02 COMMAND v1_parity_row02_test)
set_tests_properties(v1_parity_row02 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail" TIMEOUT 60)
