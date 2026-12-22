# v1 parity, behaviour: the person's /restart (card "restart"). Drives v2's engine offline (ManualClock,
# MockProcessHost, a temporary state directory) against tests/fixtures/v1-parity/restart/cases.jsonl.
# Expected to FAIL on v2 until /restart is ported (rowan/v2w-p-restart): label it so CI can hold it apart.
if(TARGET nexus_app_engine)
    set(_v1_parity_restart_fixture "${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/restart/cases.jsonl")
    add_executable(v1_parity_restart_test restart_parity_test.cpp)
    target_link_libraries(v1_parity_restart_test PRIVATE nexus_app_engine)
    target_compile_definitions(v1_parity_restart_test PRIVATE
    NEXUS_PARITY_SCRIPTS_ROOT="${CMAKE_SOURCE_DIR}"
        NEXUS_V1_PARITY_RESTART_FIXTURE="${_v1_parity_restart_fixture}")
    add_test(NAME v1_parity_restart COMMAND v1_parity_restart_test "${_v1_parity_restart_fixture}")
    set_tests_properties(v1_parity_restart PROPERTIES LABELS "behaviour;v1-parity;v1-parity-expected-fail" TIMEOUT 120)
else()
    message(FATAL_ERROR "v1-parity restart: nexus_app_engine is required")
endif()
