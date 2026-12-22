# v1-parity acceptance, PORTS row 37 (#1837). Not wired into the top-level build (no add_subdirectory): add
# `add_subdirectory(tests/behaviour/v1-parity/row-37)` inside the v2 app block of CMakeLists.txt to run it.
# Expected to FAIL on v2 at 2542e007f (tests/fixtures/v1-parity/row-37/README.md).
add_executable(v1_parity_row37_test row37_fallback_switch_bubble_test.cpp)
target_link_libraries(v1_parity_row37_test PRIVATE nexus_app_window)
add_test(NAME v1_parity_row37_fallback_switch_bubble
         COMMAND v1_parity_row37_test ${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-37 ${CMAKE_SOURCE_DIR})
set_tests_properties(v1_parity_row37_fallback_switch_bubble PROPERTIES LABELS "acceptance;v1-parity;v1-parity-expected-fail" TIMEOUT 30)
