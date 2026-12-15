# v1 parity behaviour test for nexus_duty: drives v2's MCP broker with tests/fixtures/v1-parity/duty/cases.json.
# Expected to fail until nexus_duty is ported to v2 (see the fixture's README).
add_executable(v1_parity_duty_test duty_parity_test.cpp)
target_link_libraries(v1_parity_duty_test PRIVATE nexus_app_broker nexus_app_bus)
target_include_directories(v1_parity_duty_test PRIVATE ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/core)
target_compile_definitions(v1_parity_duty_test PRIVATE
    NEXUS_DUTY_FIXTURE="${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/duty/cases.json")
if(NOT MSVC)
    target_compile_options(v1_parity_duty_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME v1_parity_duty_test COMMAND v1_parity_duty_test)
set_tests_properties(v1_parity_duty_test PROPERTIES LABELS "v1-parity;behaviour")
