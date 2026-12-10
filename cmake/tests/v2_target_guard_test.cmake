# Verifies build-ci-provenance.md H7:
# 1. Top-level CMakeLists.txt never silently falls back to v1 on iOS/Android/watchOS when NEXUS_V1_LEGACY=OFF.
# 2. Top-level CMakeLists.txt never silently drops app/ and game/ on Windows, cross-compiles, or unsupported OSes.
# Runs via `cmake -P` (zero compilation).

if(NOT DEFINED REPO_ROOT)
    get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()

set(_guard_file "${REPO_ROOT}/cmake/v2_target_guard.cmake")
set(_root_cmake "${REPO_ROOT}/CMakeLists.txt")

if(NOT EXISTS "${_guard_file}")
    message(FATAL_ERROR "FAIL (H7): missing ${_guard_file}")
endif()

file(READ "${_root_cmake}" _root_src)
if(_root_src MATCHES "if\\(NOT NEXUS_V1_LEGACY AND NOT CMAKE_SYSTEM_NAME")
    message(FATAL_ERROR "FAIL (H7): CMakeLists.txt still silently skips v2 (falling back to v1) on mobile/watch OSes")
endif()
if(NOT _root_src MATCHES "include\\(cmake/v2_target_guard\\.cmake\\)")
    message(FATAL_ERROR "FAIL (H7): CMakeLists.txt does not include cmake/v2_target_guard.cmake")
endif()
if(NOT _root_src MATCHES "nexus_check_v2_top_level_target\\(")
    message(FATAL_ERROR "FAIL (H7): CMakeLists.txt does not call nexus_check_v2_top_level_target()")
endif()

include("${_guard_file}")

function(_expect_refuse case_name sys_name cross legacy core_only expected_substr)
    nexus_check_v2_top_level_target(
        SYSTEM_NAME "${sys_name}"
        CROSSCOMPILING "${cross}"
        V1_LEGACY "${legacy}"
        V2_CORE_ONLY "${core_only}"
        OUT_MODE _mode
        OUT_ERROR _err
    )
    if(NOT _mode STREQUAL "REFUSE")
        message(FATAL_ERROR "FAIL (${case_name}): expected REFUSE, got mode='${_mode}' err='${_err}'")
    endif()
    string(FIND "${_err}" "${expected_substr}" _pos)
    if(_pos EQUAL -1)
        message(FATAL_ERROR "FAIL (${case_name}): error '${_err}' missing expected '${expected_substr}'")
    endif()
    message(STATUS "PASS (${case_name}): refused as expected -> ${_err}")
endfunction()

function(_expect_mode case_name sys_name cross legacy core_only expected_mode)
    nexus_check_v2_top_level_target(
        SYSTEM_NAME "${sys_name}"
        CROSSCOMPILING "${cross}"
        V1_LEGACY "${legacy}"
        V2_CORE_ONLY "${core_only}"
        OUT_MODE _mode
        OUT_ERROR _err
    )
    if(NOT _mode STREQUAL "${expected_mode}")
        message(FATAL_ERROR "FAIL (${case_name}): expected mode='${expected_mode}', got mode='${_mode}' err='${_err}'")
    endif()
    if(NOT _err STREQUAL "")
        message(FATAL_ERROR "FAIL (${case_name}): expected empty error, got '${_err}'")
    endif()
    message(STATUS "PASS (${case_name}): mode=${_mode}")
endfunction()

# Negative controls (must refuse loudly, including planted made-up OS name):
_expect_refuse("ios-default"        "iOS"         FALSE OFF OFF "NEXUS_V1_LEGACY=ON")
_expect_refuse("android-default"    "Android"     FALSE OFF OFF "NEXUS_V1_LEGACY=ON")
_expect_refuse("watchos-default"    "watchOS"     FALSE OFF OFF "NEXUS_V1_LEGACY=ON")
_expect_refuse("windows-silent"     "Windows"     FALSE OFF OFF "NEXUS_V2_CORE_ONLY=ON")
_expect_refuse("freebsd-silent"     "FreeBSD"     FALSE OFF OFF "NEXUS_V2_CORE_ONLY=ON")
_expect_refuse("fictional-os"       "FictionalOS" FALSE OFF OFF "NEXUS_V2_CORE_ONLY=ON")
_expect_refuse("linux-cross-silent" "Linux"       TRUE  OFF OFF "NEXUS_V2_CORE_ONLY=ON")

# Explicit positive modes:
_expect_mode("linux-native-v2"      "Linux"       FALSE OFF OFF "UNIFIED")
_expect_mode("darwin-native-v2"     "Darwin"      FALSE OFF OFF "UNIFIED")
_expect_mode("windows-core-only"    "Windows"     FALSE OFF ON  "CORE_ONLY")
_expect_mode("linux-cross-core"     "Linux"       TRUE  OFF ON  "CORE_ONLY")
_expect_mode("watchos-v1-explicit"  "watchOS"     FALSE ON  OFF "V1_LEGACY")
_expect_mode("ios-v1-explicit"      "iOS"         FALSE ON  OFF "V1_LEGACY")
_expect_mode("android-v1-explicit"  "Android"     FALSE ON  OFF "V1_LEGACY")

message(STATUS "v2_target_guard_test: all 14 checks passed")
