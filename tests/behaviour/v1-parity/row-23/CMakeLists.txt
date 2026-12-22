# v1 parity, PORTS row 23: stopped is the person's stop; turn-ended, session-broke, off-duty; human removed.
# Not wired into the build yet (one writer per path): the wiring is a one-line add_subdirectory, proposed for Stella
# in /Volumes/nova/ai/rowan/working/v2w/row-23.md. Expected to FAIL on v2 today (that is the point).
get_filename_component(row23_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
if(TARGET nexus_app_bus AND TARGET nexus_app_broker)
    add_executable(v1_parity_row23_test row23_stopped_kinds_test.cpp)
    target_link_libraries(v1_parity_row23_test PRIVATE nexus_app_bus nexus_app_broker)
    target_include_directories(v1_parity_row23_test PRIVATE ${row23_root})
    target_compile_definitions(v1_parity_row23_test PRIVATE
        ROW23_FIXTURE_DIR="${row23_root}/tests/fixtures/v1-parity/row-23")
    add_test(NAME v1_parity_row23_test COMMAND v1_parity_row23_test)
    set_tests_properties(v1_parity_row23_test PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail")
else()
    message(FATAL_ERROR "v1-parity row-23: nexus_app_bus and nexus_app_broker are required")
endif()
