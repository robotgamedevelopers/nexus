# v1 parity, PORTS row 17: `/agents` and the post-switch "go on" prompt, against v2's A8 session coordinator.
# Expected to fail on v2 until the row is ported (see row17_agents_switch_test.cpp). Wired in by one line where the
# app tree is built: add_subdirectory(${CMAKE_SOURCE_DIR}/tests/behaviour/v1-parity/row-17 v1-parity-row-17)
if(TARGET nexus_app_drivers)
    add_executable(v1_parity_row17_test row17_agents_switch_test.cpp)
    target_link_libraries(v1_parity_row17_test PRIVATE nexus_app_drivers)
    target_compile_definitions(v1_parity_row17_test PRIVATE
        NEXUS_V1_PARITY_ROW17_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-17")
    add_test(NAME v1_parity_row17 COMMAND v1_parity_row17_test)
    set_tests_properties(v1_parity_row17 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail" TIMEOUT 60)
else()
    message(FATAL_ERROR "v1-parity row-17: nexus_app_drivers is required")
endif()
