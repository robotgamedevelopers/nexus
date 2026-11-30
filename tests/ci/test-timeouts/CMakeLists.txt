# Planted cases for cmake/no_test_timeouts.cmake (.github/test-timeouts-selftest.sh configures this with
# NEXUS_TLC_UNCAPPED ON and OFF): a test with its own cap, one in a subdirectory with a longer one, and one with none.
cmake_minimum_required(VERSION 3.28)
project(test_timeouts_planted LANGUAGES NONE)
enable_testing()
option(NEXUS_TLC_UNCAPPED "" OFF)
add_test(NAME capped COMMAND ${CMAKE_COMMAND} -E true)
set_tests_properties(capped PROPERTIES TIMEOUT 2)
add_test(NAME uncapped_by_name COMMAND ${CMAKE_COMMAND} -E true)
add_subdirectory(sub)
include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/no_test_timeouts.cmake)
