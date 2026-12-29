# v1 parity, roadmap row 2.7 (t-sp-wakes): wakes as in v1.0.80 on v2's engine (its DriverSessionManager and BusEngine as
# the server wires them), offline: a ManualClock, a scripted ProcessHost, a state directory of the test's own.
# Each case names the v1.0.80 test case it states. One program, two tests that run side by side, both in the gate
# (../gate.txt): v1_parity_wakes (the driver's wakes, and a timed message that starts a driver) and
# v1_parity_wakes_timers (--timers: the timed messages).
add_executable(v1_parity_wakes_test wakes_parity_test.cpp)
target_link_libraries(v1_parity_wakes_test PRIVATE nexus_app_engine)
target_compile_definitions(v1_parity_wakes_test PRIVATE NEXUS_PARITY_SCRIPTS_ROOT="${CMAKE_SOURCE_DIR}")
add_test(NAME v1_parity_wakes COMMAND v1_parity_wakes_test)
set_tests_properties(v1_parity_wakes PROPERTIES LABELS "behaviour;v1-parity" TIMEOUT 120)
add_test(NAME v1_parity_wakes_timers COMMAND v1_parity_wakes_test --timers)
set_tests_properties(v1_parity_wakes_timers PROPERTIES LABELS "behaviour;v1-parity" TIMEOUT 120)
