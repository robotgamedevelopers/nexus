# v1-parity row 67. The pin check reads a local Prax clone (PRAX_GIT) and does not fetch.
# This job has no Prax clone, so the check is a CMake error and can never pass here.
# Labelled v1-parity-not-run: the gate and the inverse do not count it as a pass or as an expected failure.
add_test(NAME v1_parity_row67
    COMMAND ${CMAKE_COMMAND} -DREPO=${CMAKE_SOURCE_DIR}
            -DPRAX_GIT=${PRAX_GIT}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/prax_main_pin_check.cmake)
set_tests_properties(v1_parity_row67 PROPERTIES
    LABELS "v1-parity;v1-parity-not-run"
    TIMEOUT 60)
