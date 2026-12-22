# v1 parity, card ws-tools (nexus_sprint, nexus_tools, nexus_go_cache_clean): the behaviour test against v2's MCP
# surface (app/broker), with the fixture and stub binaries of tests/fixtures/v1-parity/ws-tools. Added from
# app/CMakeLists.txt's NEXUS_APP_TESTS block:
#   add_subdirectory(${PROJECT_SOURCE_DIR}/../tests/behaviour/v1-parity/ws-tools v1_parity_ws_tools)
set(v1_parity_ws_tools_cases "${CMAKE_CURRENT_LIST_DIR}/../../../fixtures/v1-parity/ws-tools/cases.json")
cmake_path(NORMAL_PATH v1_parity_ws_tools_cases)
add_executable(v1_parity_ws_tools_test v1_parity_ws_tools_test.cpp)
target_link_libraries(v1_parity_ws_tools_test PRIVATE nexus_app_broker)
target_compile_definitions(v1_parity_ws_tools_test PRIVATE NEXUS_V1_PARITY_WS_TOOLS_CASES="${v1_parity_ws_tools_cases}")
add_test(NAME v1_parity_ws_tools_test COMMAND v1_parity_ws_tools_test "${v1_parity_ws_tools_cases}")
set_tests_properties(v1_parity_ws_tools_test PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
