# Planted cases for .github/ctest.sh (ctest-selftest.sh runs them): one test that passes, one that skips by its
# SKIP_RETURN_CODE, one disabled, and one whose program was never built. The wrapper must pass the first and fail the
# other three, and fail a selection of none.
cmake_minimum_required(VERSION 3.28)
project(ctest_skips NONE)
enable_testing()
add_test(NAME passes COMMAND ${CMAKE_COMMAND} -E true)
set_tests_properties(passes PROPERTIES LABELS passes)
add_test(NAME skips COMMAND sh -c "exit 77")
set_tests_properties(skips PROPERTIES LABELS skips SKIP_RETURN_CODE 77)
add_test(NAME disabled COMMAND ${CMAKE_COMMAND} -E true)
set_tests_properties(disabled PROPERTIES LABELS disabled DISABLED TRUE)
# A trace check's shape: its command is cmake, which is there, and the walk it starts is a program of the build that
# was not built. ctest would run it and pass it, as its command never looks; ctest.sh refuses it before the run.
add_test(NAME missing-program COMMAND ${CMAKE_COMMAND} -E true)
set_tests_properties(missing-program PROPERTIES LABELS missing-program)
# The tables cmake/tiers.cmake writes for the project (one line a test with its targets; one a target with its file).
file(WRITE "${CMAKE_BINARY_DIR}/test-targets.txt" "passes\nskips\ndisabled\nmissing-program planted_walk\n")
file(WRITE "${CMAKE_BINARY_DIR}/target-files.txt" "planted_walk ${CMAKE_BINARY_DIR}/tests/planted_walk\n")
