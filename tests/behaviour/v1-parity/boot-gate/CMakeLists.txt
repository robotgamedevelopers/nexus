# v1 parity, roadmap row 2.3 (t-sp-boot-gate): Grok, Antigravity and Muse wait for their session id before the first
# prompt, and history replayed on a session load is dropped (Codex driven too, Claude once for contrast).
# Drives app/drivers DriverSessionManager over MockProcessHost stand-ins; no fixture: what v1.0.80 does is stated in
# the test with its file and line (README.md). Expected to fail until row 2.3 lands; the count of checks that pass
# today is in ../expected-fail.tsv.
add_executable(v1_parity_boot_gate_test boot_gate_test.cpp)
target_link_libraries(v1_parity_boot_gate_test PRIVATE nexus_app_drivers)
if(NOT MSVC)
    target_compile_options(v1_parity_boot_gate_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME v1_parity_boot_gate COMMAND v1_parity_boot_gate_test)
set_tests_properties(v1_parity_boot_gate PROPERTIES LABELS "v1-parity;v1-parity-expected-fail" TIMEOUT 60)
