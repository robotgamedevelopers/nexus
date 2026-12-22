# v1 parity, PORTS row 43 (v1.0.72, PR #1750): commands against uploads in the window (A10/A11).
# Not wired into a parent build here (one writer per path); add with
#   add_subdirectory(${CMAKE_SOURCE_DIR}/tests/behaviour/v1-parity/row-43 v1_parity_row_43)
# after app/window, so nexus_app_window exists. Expected to fail on v2 at 2542e007f: see row_43_test.cpp.
add_executable(v1_parity_row_43 row_43_test.cpp)
target_compile_features(v1_parity_row_43 PRIVATE cxx_std_17)
target_link_libraries(v1_parity_row_43 PRIVATE nexus_app_window)
add_test(NAME v1_parity_row_43
         COMMAND v1_parity_row_43 ${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-43)
set_tests_properties(v1_parity_row_43 PROPERTIES LABELS "acceptance;v1-parity;v1-parity-expected-fail" TIMEOUT 60)
