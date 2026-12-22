# v1 parity, PORTS row 70 (v1.0.72, #1778): renderer update library validation. Not wired into the tree yet: the
# top-level CMakeLists.txt needs `add_subdirectory(tests/behaviour/v1-parity/row-70)` after app/ (row-70 report).
set(row70_fixture "${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/row-70")

add_test(NAME v1_parity_row70_signing
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}" "-DFIXTURE=${row70_fixture}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/signing_check.cmake")
set_tests_properties(v1_parity_row70_signing PROPERTIES LABELS "unit;v1-parity;v1-parity-expected-fail" TIMEOUT 60)

if(TARGET nexus_app_runtime)
    add_executable(v1_parity_row70_reload_gate reload_gate_test.cpp)
    set_target_properties(v1_parity_row70_reload_gate PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_link_libraries(v1_parity_row70_reload_gate PRIVATE nexus_app_runtime)
    add_test(NAME v1_parity_row70_reload_gate COMMAND v1_parity_row70_reload_gate "${row70_fixture}")
    set_tests_properties(v1_parity_row70_reload_gate PROPERTIES LABELS "unit;v1-parity;v1-parity-expected-fail" TIMEOUT 30)
else()
    message(FATAL_ERROR "v1-parity row-70: nexus_app_runtime is required for the reload gate")
endif()
