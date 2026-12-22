# v1 parity, card `stop`: /stop and stay-stopped on v2's engine, against tests/fixtures/v1-parity/stop.
# Added from the top-level CMakeLists.txt's unified (v2) branch, after add_subdirectory(app):
#   add_subdirectory(tests/behaviour/v1-parity/stop)
# Expected to fail until the stay-stopped port lands (roadmap t-v2-stay-stopped, t-v2-grey-pip, t-v2-stop-blank-slate),
# so it carries the `v1-parity` label and WILL_FAIL is not set: a red result is the honest one.
add_executable(v1_parity_stop_test stop_parity_test.cpp)
target_link_libraries(v1_parity_stop_test PRIVATE nexus_app_engine)
target_compile_definitions(v1_parity_stop_test PRIVATE
    NEXUS_PARITY_SCRIPTS_ROOT="${CMAKE_SOURCE_DIR}"
    NEXUS_V1_PARITY_STOP_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/stop")
add_test(NAME v1_parity_stop_test COMMAND v1_parity_stop_test)
set_tests_properties(v1_parity_stop_test PROPERTIES LABELS "unit;v1-parity;v1-parity-expected-fail" TIMEOUT 60)
