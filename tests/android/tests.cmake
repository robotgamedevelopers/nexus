# The Android build's own tests, included by cmake/android.cmake once its targets are made (a deferred call, which may
# not add a directory). Every test of an Android build runs on the build machine through qemu's user mode, ctest's
# emulator (cmake/android.cmake): the shared libraries' unit tests (tests/sync, tests/accounts, tests/wire, ...) as
# the desktop runs them, and these.
#
# android_unit_build_parts: the build holds no processes and no macOS (src/build_parts.h), and the program is Android
# arm64's. Its reversed witness, android_unit_build_parts_planted, expects processes and must fail.

add_executable(android_unit_build_parts ${PROJECT_SOURCE_DIR}/tests/android/build_parts_unit.cpp)
target_compile_options(android_unit_build_parts PRIVATE ${NEXUS_WARNINGS})
target_include_directories(android_unit_build_parts PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME android_unit_build_parts COMMAND android_unit_build_parts)
set_tests_properties(android_unit_build_parts PROPERTIES LABELS "unit;android" TIMEOUT 30)

add_executable(android_unit_build_parts_planted ${PROJECT_SOURCE_DIR}/tests/android/build_parts_unit.cpp)
target_compile_options(android_unit_build_parts_planted PRIVATE ${NEXUS_WARNINGS})
target_compile_definitions(android_unit_build_parts_planted PRIVATE NEXUS_TEST_EXPECT_PROCESSES=1)
target_include_directories(android_unit_build_parts_planted PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME android_unit_build_parts_planted COMMAND android_unit_build_parts_planted)
set_tests_properties(android_unit_build_parts_planted PROPERTIES LABELS "unit;android" TIMEOUT 30 WILL_FAIL TRUE)
