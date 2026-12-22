# v1-parity row 67. The pin check reads a local Prax clone (PRAX_GIT) and does not fetch.
# This job has no clone, so the test is marked v1-parity-expected-fail. A missing clone fails the
# test (it stays in LastTestsFailed) rather than failing configure.
add_test(NAME v1_parity_row67
    COMMAND ${CMAKE_COMMAND} -DREPO=${CMAKE_SOURCE_DIR}
            -DPRAX_GIT=${PRAX_GIT}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/prax_main_pin_check.cmake)
set_tests_properties(v1_parity_row67 PROPERTIES
    LABELS "v1-parity;v1-parity-expected-fail"
    TIMEOUT 60)
