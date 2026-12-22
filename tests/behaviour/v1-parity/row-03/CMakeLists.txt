# v1 parity, PORTS row 3 (#1900, #1841): Claude --resume fallback retired after an answered turn.
# Not yet wired into the build (one writer per path): the parent needs, after app/drivers is added,
#   add_subdirectory(tests/behaviour/v1-parity/row-03)
# nexus_app_drivers is EXCLUDE_FROM_ALL in app/drivers; linking it here builds it.
add_executable(v1_parity_row03_test row03_resume_test.cpp)
target_link_libraries(v1_parity_row03_test PRIVATE nexus_app_drivers)
target_compile_definitions(v1_parity_row03_test PRIVATE
    ROW03_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/row-03")
add_test(NAME v1_parity_row03 COMMAND v1_parity_row03_test)
set_tests_properties(v1_parity_row03 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail" TIMEOUT 60)
