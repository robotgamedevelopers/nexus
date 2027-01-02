# The shipped nexus has none of the server's test seams (src/server/test_seams.h): no environment variable a test sets
# to steer the server (a gate in front of the store's flushes that can cut the journal and SIGKILL the server, a
# shorter wait for a held store lock, a shorter drain). Run as `cmake -DBINARY=<the program> -P no_test_seams.cmake`,
# as the unit test nexus_no_test_seams. It fails, loudly, on a binary that holds a seam's name (the server reads each
# seam by name, so a binary without the name cannot read it), and on a binary it cannot read. (Run on this file
# itself, it fails: the test nexus_no_test_seams_detects, which shows that the check can fail.)
if(NOT DEFINED BINARY OR NOT EXISTS "${BINARY}")
    message(FATAL_ERROR "no_test_seams: no binary to check (BINARY=${BINARY})")
endif()
file(STRINGS "${BINARY}" found REGEX "NEXUS_TEST_FLUSH_GATE|NEXUS_TEST_HELD_WAIT_MS|NEXUS_TEST_HOUSE_HOLD_MS|NEXUS_TEST_LOOK_HOLD|NEXUS_DRAIN_MS|NEXUS_WSL_RELAY")
if(found)
    # The first word is one token, so that CMake's wrapping of the message never splits what the test looks for.
    message(FATAL_ERROR "no_test_seams:FOUND ${BINARY} reads a test seam from its environment; only the test build "
        "nexus-server-seams may (src/server/test_seams.h)")
endif()
message(STATUS "no_test_seams: ${BINARY} reads none of the test seams")
