# The shipped nexus has none of the client lock's stand-in authenticator (src/lock_test_authenticator.cpp, CMake option
# NEXUS_TEST_AUTHENTICATOR): run as `cmake -DBINARY=<the app's executable> -P no_test_authenticator.cmake`, after every
# link of the app and as the unit test nexus_no_test_authenticator. It fails, loudly, on a binary that holds the
# stand-in's words (cmake/stand_in_markers.cmake, the one list, which `builds place` checks too), and on a binary it
# cannot read. (Run on the list's file, it fails: the test
# nexus_no_test_authenticator_detects, which shows that the check can fail.)
if(NOT DEFINED BINARY OR NOT EXISTS "${BINARY}" OR IS_DIRECTORY "${BINARY}")
    message(FATAL_ERROR "no_test_authenticator:FAIL not a readable binary (BINARY=${BINARY})")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/stand_in_markers.cmake")
list(JOIN NEXUS_STAND_IN_MARKERS "|" nexus_stand_in_regex)
file(STRINGS "${BINARY}" found REGEX "${nexus_stand_in_regex}")
if(found)
    # The first word is one token, so that CMake's wrapping of the message never splits what the test looks for.
    message(FATAL_ERROR "no_test_authenticator:FOUND ${BINARY} holds the lock's stand-in authenticator, which unlocks "
        "with no real check; a build that ships must have NEXUS_TEST_AUTHENTICATOR OFF")
endif()
message(STATUS "no_test_authenticator: ${BINARY} has none of the stand-in")
