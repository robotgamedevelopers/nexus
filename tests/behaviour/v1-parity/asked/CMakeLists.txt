# v1 parity, nexus_asked: v2's broker against v1's expected behaviour (tests/fixtures/v1-parity/asked).
# Included from the top level with add_subdirectory(tests/behaviour/v1-parity/asked) once app/ is built (UNIFIED);
# expected to fail until nexus_asked is ported to the broker.
add_executable(v1_parity_asked_test asked_parity_test.cpp)
target_link_libraries(v1_parity_asked_test PRIVATE nexus_app_broker)
target_compile_features(v1_parity_asked_test PRIVATE cxx_std_17)
add_test(NAME v1_parity_asked
         COMMAND v1_parity_asked_test ${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/asked/cases.json)
set_tests_properties(v1_parity_asked PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
