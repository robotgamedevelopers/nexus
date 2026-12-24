# v1 parity, card `peer-start` (roadmap row 2.6, t-sp-peer-start): another AI's message to an AI whose driver is not
# running, on v2's engine (its DriverSessionManager and BusEngine together), against v1.0.80's behaviour as the test's
# header quotes it, file and line. Offline: a ManualClock, a scripted process host, a working directory of its own.
# In the v1-parity gate since row 2.6 landed (../gate.txt): do not mark it v1-parity-expected-fail while it passes.
add_executable(v1_parity_peer_start_test peer_start_parity_test.cpp)
target_link_libraries(v1_parity_peer_start_test PRIVATE nexus_app_engine)
target_compile_definitions(v1_parity_peer_start_test PRIVATE NEXUS_PARITY_SCRIPTS_ROOT="${CMAKE_SOURCE_DIR}")
add_test(NAME v1_parity_peer_start_test COMMAND v1_parity_peer_start_test)
set_tests_properties(v1_parity_peer_start_test PROPERTIES LABELS "unit;v1-parity" TIMEOUT 300)
