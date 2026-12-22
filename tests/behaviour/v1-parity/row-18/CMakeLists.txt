# v1-parity row 18: Muse `wonder` sub-agent at medium effort (main #1217). Not yet added to the top-level build:
# add `add_subdirectory(tests/behaviour/v1-parity/row-18)` after app/ is configured (the target needs
# nexus_app_drivers). Label v1_parity; expected to fail on v2 until app/drivers carries the port.
if(TARGET nexus_app_drivers)
    add_executable(v1_parity_row18_test row18_wonder_effort_test.cpp)
    target_link_libraries(v1_parity_row18_test PRIVATE nexus_app_drivers)
    add_test(NAME v1_parity_row18 COMMAND v1_parity_row18_test
             ${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-18)
    set_tests_properties(v1_parity_row18 PROPERTIES LABELS "v1_parity;v1-parity-expected-fail" TIMEOUT 60)
else()
    message(FATAL_ERROR "v1-parity row-18: nexus_app_drivers is required")
endif()
