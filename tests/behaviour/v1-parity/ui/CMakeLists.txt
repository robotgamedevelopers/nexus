# v1 parity, nexus_ui: v2's MCP surface driven with v1's recorded behaviour (README in tests/fixtures/v1-parity/ui).
# Expected to fail until nexus_ui is ported to v2. Needs the broker library (app/broker).
add_executable(v1_parity_ui_test ui_parity_test.cpp)
target_link_libraries(v1_parity_ui_test PRIVATE nexus_app_broker)
target_compile_definitions(v1_parity_ui_test PRIVATE
    NEXUS_V1_PARITY_UI_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/ui/cases.json")
add_test(NAME v1_parity_ui COMMAND v1_parity_ui_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
set_tests_properties(v1_parity_ui PROPERTIES LABELS "behaviour;v1-parity")
