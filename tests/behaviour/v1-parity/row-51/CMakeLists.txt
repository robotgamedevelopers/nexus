# PORTS row 51 behaviour test (not yet added to the tree's build; whoever wires v1-parity adds this directory).
# row51_v1: the positive control on v1's legacy code, passes. row51_v2: the acceptance test on v2, fails until ported.
if(NOT WIN32)
    set(ROW51_FIXTURE "${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/row-51")
    add_executable(row51_v1 row51_test.cpp "${PROJECT_SOURCE_DIR}/src/server/log_stamp.cpp")
    target_compile_definitions(row51_v1 PRIVATE ROW51_BIND_V1)
    target_include_directories(row51_v1 PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME v1_parity_row51_v1 COMMAND row51_v1 "${ROW51_FIXTURE}")
    add_executable(row51_v2 row51_test.cpp)
    target_include_directories(row51_v2 PRIVATE "${PROJECT_SOURCE_DIR}")
    add_test(NAME v1_parity_row51_v2 COMMAND row51_v2 "${ROW51_FIXTURE}")
set_tests_properties(v1_parity_row51_v2 PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
endif()
