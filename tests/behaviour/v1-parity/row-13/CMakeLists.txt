# v1 parity, PORTS row 13 (PR #935): the restart notice only after a real restart, on every harness.
# Added from app/drivers/CMakeLists.txt (inside if(APP_DRIVERS_TESTS)), where nexus_app_drivers is defined:
#   add_subdirectory(${CMAKE_SOURCE_DIR}/tests/behaviour/v1-parity/row-13 ${CMAKE_CURRENT_BINARY_DIR}/v1-parity-row-13)
# Expected to fail on v2 today (S3 Antigravity reload note, S5 Claude stopped note): labelled v1-parity, not unit.
add_executable(v1_parity_row13_test restart_notice_test.cpp)
target_link_libraries(v1_parity_row13_test PRIVATE nexus_app_drivers)
target_compile_definitions(v1_parity_row13_test PRIVATE
    ROW13_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-13/cases.json")
if(NOT MSVC)
    target_compile_options(v1_parity_row13_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME v1_parity_row13 COMMAND v1_parity_row13_test)
set_tests_properties(v1_parity_row13 PROPERTIES LABELS "v1-parity;v1-parity-expected-fail" TIMEOUT 60)
