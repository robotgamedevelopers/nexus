# v1 parity, PORTS row 7: Muse images on prompts, steers and MCP results (see README.md).
# Not yet added to the top-level build: add_subdirectory(tests/behaviour/v1-parity/row-07) where the app tests are.
add_executable(v1_parity_row07_test row07_muse_images_test.cpp)
target_link_libraries(v1_parity_row07_test PRIVATE nexus_app_drivers)
target_compile_definitions(v1_parity_row07_test PRIVATE
    ROW07_FIXTURE="${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-07/cases.json")
add_test(NAME v1_parity_row07 COMMAND v1_parity_row07_test)
set_tests_properties(v1_parity_row07 PROPERTIES LABELS "unit;v1-parity;v1-parity-expected-fail" TIMEOUT 60)
