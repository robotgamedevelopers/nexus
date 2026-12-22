# v1 parity, nexus_sandbox: the behaviour test against v2's MCP surface (app/broker), with the fixture of
# tests/fixtures/v1-parity/sandbox. Not wired into the build yet: add_subdirectory this directory beside app/ (its
# nexus_app_broker target), as app/CMakeLists.txt's tests are.
set(v1_parity_sandbox_cases "${CMAKE_CURRENT_LIST_DIR}/../../../fixtures/v1-parity/sandbox/cases.json")
cmake_path(NORMAL_PATH v1_parity_sandbox_cases)
add_executable(v1_parity_sandbox_test v1_parity_sandbox_test.cpp)
target_link_libraries(v1_parity_sandbox_test PRIVATE nexus_app_broker)
target_compile_definitions(v1_parity_sandbox_test PRIVATE NEXUS_V1_PARITY_SANDBOX_CASES="${v1_parity_sandbox_cases}")
add_test(NAME v1_parity_sandbox_test COMMAND v1_parity_sandbox_test "${v1_parity_sandbox_cases}")
set_tests_properties(v1_parity_sandbox_test PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
