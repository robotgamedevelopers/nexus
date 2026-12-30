# v2 has no core/window/hotkey_owner.h. The test fails here, with a PARITY line,
# instead of exiting 0 and matching a failure regex.
message(STATUS "MISSING on v2: core/window/hotkey_owner.h (one hotkey owner decision shared by setup and core/window/linux.cpp)")
# The lines common/v1_check.h prints (this card is a script, so it writes them itself): one case, one failed check.
# The missing header is this card's one expected failure (row 4.7); this script only runs when the header is
# absent (row-65/CMakeLists.txt), so the case always fails. A present header registers the binary instead.
execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "CASE v1_parity_row65_v2 hotkey-owner fail failed=1 checks=1")
execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "V1-CARD v1_parity_row65_v2 checks=1 failed=1 cases=1 listed=1 list=yes")
execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "PARITY v1_parity_row65_v2 passed=0 failed=1")
if(DEFINED ENV{NEXUS_PARITY_DIR})
    file(WRITE "$ENV{NEXUS_PARITY_DIR}/v1_parity_row65_v2" "PARITY v1_parity_row65_v2 passed=0 failed=1
")
endif()
message(FATAL_ERROR "MISSING on v2: core/window/hotkey_owner.h")
