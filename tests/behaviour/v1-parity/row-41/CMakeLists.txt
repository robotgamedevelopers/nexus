# v1 parity, PORTS row 41 (v1 #1909): server terminal mouse reports. Not wired into the tree by this branch.
# The port adds `add_subdirectory(tests/behaviour/v1-parity/row-41)` and links its make_row41_terminal() definition
# into the test executable (target_link_libraries(v1parity_row41 PRIVATE <its tab library>)).
add_executable(v1parity_row41 row41_mouse_reports_test.cpp)
target_include_directories(v1parity_row41 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(v1parity_row41 PRIVATE cxx_std_20)
add_test(NAME v1parity_row41_mouse_reports
         COMMAND v1parity_row41 ${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-41/cases.tsv)
set_tests_properties(v1parity_row41_mouse_reports PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME v1parity_row41_fixture_self_check
           COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py
                   ${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-41/cases.tsv)
else()
  message(FATAL_ERROR "v1-parity row-41: Python 3 is required for v1parity_row41_fixture_self_check")
endif()
