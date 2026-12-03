// What an Android build of the client holds (src/build_parts.h): no processes and no macOS, as on iOS, so the terminal
// tabs, the attachments' upload and the link over /usr/bin/ssh are left out of the build rather than built to fail. Run
// on the build machine through qemu's user mode (cmake/android.cmake), which also proves the program is the target's.
//
// Built twice: as it is (android_unit_build_parts), and with NEXUS_TEST_EXPECT_PROCESSES=1
// (android_unit_build_parts_planted), the reversed witness, which must fail.
//
// Usage: android_unit_build_parts

#include <cstdio>

#include "build_parts.h"

#ifndef NEXUS_TEST_EXPECT_PROCESSES
#define NEXUS_TEST_EXPECT_PROCESSES 0
#endif

int main() {
    int failures = 0;
#if !defined(__ANDROID__) || !defined(__aarch64__)
    std::fprintf(stderr, "android_unit_build_parts: built for another target than Android arm64\n");
    ++failures;
#endif
    if (NEXUS_PROCESSES != NEXUS_TEST_EXPECT_PROCESSES) {
        std::fprintf(stderr, "android_unit_build_parts: NEXUS_PROCESSES is %d, expected %d\n", NEXUS_PROCESSES,
                     NEXUS_TEST_EXPECT_PROCESSES);
        ++failures;
    }
    if (NEXUS_MACOS != 0) {
        std::fprintf(stderr, "android_unit_build_parts: NEXUS_MACOS is %d on Android\n", NEXUS_MACOS);
        ++failures;
    }
    if (failures == 0) std::printf("android_unit_build_parts: ok\n");
    return failures == 0 ? 0 : 1;
}
