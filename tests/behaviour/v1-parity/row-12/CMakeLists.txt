# v1 parity, PORTS row 12. Not wired into any parent CMakeLists (one writer per path): add
#   add_subdirectory(tests/behaviour/v1-parity/row-12)
# where nexus_app_drivers_base is defined. Expected to fail on v2 today (see row12_parity_test.cpp).
add_executable(v1_parity_row12_test row12_parity_test.cpp)
target_link_libraries(v1_parity_row12_test PRIVATE nexus_app_drivers_base)
target_compile_definitions(v1_parity_row12_test PRIVATE
    ROW12_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-12")
add_test(NAME v1_parity_row12 COMMAND v1_parity_row12_test)
set_tests_properties(v1_parity_row12 PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
