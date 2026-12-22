# v1 parity, card `own`: nexus_own and the ended-work notice, v2 against v1's behaviour as data
# (tests/fixtures/v1-parity/own). Expected to fail until the port lands; see own_parity_test.cpp.
add_executable(v1_parity_own_test own_parity_test.cpp)
target_sources(v1_parity_own_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../../app/engine/own_port.cpp)
target_link_libraries(v1_parity_own_test PRIVATE nexus_app_broker nexus_app_jobs)
target_compile_features(v1_parity_own_test PRIVATE cxx_std_17)
target_compile_definitions(v1_parity_own_test PRIVATE
    NEXUS_OWN_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/own/cases.json")
add_test(NAME v1_parity_own COMMAND v1_parity_own_test)
set_tests_properties(v1_parity_own PROPERTIES LABELS "behaviour;v1-parity")
