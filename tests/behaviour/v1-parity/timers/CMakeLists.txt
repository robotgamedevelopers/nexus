# v1 parity, card "timers": the behaviour test that runs tests/fixtures/v1-parity/timers/cases.json against v2's MCP
# surface on a fake clock. Both names run that fixture. --current-v1 keeps the second name off the fixture path.
add_executable(v1_parity_timers_test timers_parity_test.cpp)
target_link_libraries(v1_parity_timers_test PRIVATE nexus_app_broker nexus_app_bus)
target_include_directories(v1_parity_timers_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../.. ${CMAKE_CURRENT_SOURCE_DIR}/../../../../app/bus)
target_compile_definitions(v1_parity_timers_test PRIVATE
    NEXUS_TIMERS_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/timers/cases.json")
add_test(NAME v1_parity_timers COMMAND v1_parity_timers_test)
set_tests_properties(v1_parity_timers PROPERTIES LABELS "v1-parity;behaviour")

add_test(NAME timers_current_v1 COMMAND v1_parity_timers_test --current-v1)
set_tests_properties(timers_current_v1 PROPERTIES LABELS "behaviour")
