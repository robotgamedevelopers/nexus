# v1 parity, nexus_ui: v2's MCP surface driven with v1's recorded behaviour (README in tests/fixtures/v1-parity/ui).
# The server is given the port's layer (app/broker/ui_tool.h) over the real scripts/views/theme.star and an in-memory store.
# Needs the broker and Starlark host libraries; built when NEXUS_V1_PARITY_TESTS is on (root CMakeLists.txt).
get_filename_component(v1_parity_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
add_executable(v1_parity_ui_test ui_parity_test.cpp)
target_include_directories(v1_parity_ui_test PRIVATE ${v1_parity_root})
target_link_libraries(v1_parity_ui_test PRIVATE nexus_app_broker nexus_app_starlark)
target_compile_definitions(v1_parity_ui_test PRIVATE
    NEXUS_V1_PARITY_UI_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/ui/cases.json"
    NEXUS_V1_PARITY_UI_THEME_STAR="${CMAKE_CURRENT_SOURCE_DIR}/../../../../scripts/views/theme.star")
add_test(NAME v1_parity_ui COMMAND v1_parity_ui_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
set_tests_properties(v1_parity_ui PROPERTIES LABELS "behaviour;v1-parity;v1-parity-not-run")
