# v1 parity acceptance, PORTS row 26 (#1012): a cut turn's messages, returned or given again.
# Needs the app/bus target (nexus_app_bus). Expected to fail on v2 until the row is ported: labelled v1-parity and v1-parity-expected-fail. WILL_FAIL is not set
# is not set on purpose, so the gap shows.
add_executable(v1_parity_row26_test row26_cut_turn_return_test.cpp)
target_link_libraries(v1_parity_row26_test PRIVATE nexus_app_bus)
target_compile_features(v1_parity_row26_test PRIVATE cxx_std_17)
target_compile_definitions(v1_parity_row26_test PRIVATE
    NEXUS_V1_PARITY_ROW26_FIXTURE="${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/row-26")
add_test(NAME v1_parity_row26 COMMAND v1_parity_row26_test
         ${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/row-26)
set_tests_properties(v1_parity_row26 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail")
