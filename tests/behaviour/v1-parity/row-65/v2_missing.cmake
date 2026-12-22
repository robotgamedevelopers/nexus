# v2 has no core/window/hotkey_owner.h. The test fails here, with a PARITY line,
# instead of exiting 0 and matching a failure regex.
message(STATUS "MISSING on v2: core/window/hotkey_owner.h (one hotkey owner decision shared by setup and core/window/linux.cpp)")
execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "PARITY v1_parity_row65_v2 passed=0 failed=1")
if(DEFINED ENV{NEXUS_PARITY_DIR})
    file(WRITE "$ENV{NEXUS_PARITY_DIR}/v1_parity_row65_v2" "PARITY v1_parity_row65_v2 passed=0 failed=1
")
endif()
message(FATAL_ERROR "MISSING on v2: core/window/hotkey_owner.h")
