# Verifies build-ci-provenance.md H7:
# 1. Top-level CMakeLists.txt never silently falls back to v1 on iOS/Android/watchOS when NEXUS_V1_LEGACY=OFF.
# 2. Top-level CMakeLists.txt never silently drops app/ and scripts/ on Windows, cross-compiles, or unsupported OSes.
# 3. Explicit -DNEXUS_V1_LEGACY=ON prints a visible STATUS line ("configuring the v1 tree: NEXUS_V1_LEGACY=ON").
# 4. Real `cmake -S <repo> -B <scratch>` invocations refuse FictionalOS, watchOS, iOS, and Windows loudly (zero network).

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
if(NOT _root_src MATCHES "configuring the v1 tree: NEXUS_V1_LEGACY=ON")
    message(FATAL_ERROR "FAIL (H7): CMakeLists.txt does not log STATUS 'configuring the v1 tree: NEXUS_V1_LEGACY=ON'")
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
    message(STATUS "PASS (${case_name}): refused as expected")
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

# Unit checks of nexus_check_v2_top_level_target (14 cases):
_expect_refuse("ios-default"        "iOS"         FALSE OFF OFF "NEXUS_V1_LEGACY=ON")
_expect_refuse("android-default"    "Android"     FALSE OFF OFF "NEXUS_V1_LEGACY=ON")
_expect_refuse("watchos-default"    "watchOS"     FALSE OFF OFF "NEXUS_V1_LEGACY=ON")
_expect_refuse("windows-silent"     "Windows"     FALSE OFF OFF "NEXUS_V2_CORE_ONLY=ON")
_expect_refuse("freebsd-silent"     "FreeBSD"     FALSE OFF OFF "NEXUS_V2_CORE_ONLY=ON")
_expect_refuse("fictional-os"       "FictionalOS" FALSE OFF OFF "NEXUS_V2_CORE_ONLY=ON")
_expect_refuse("linux-cross-silent" "Linux"       TRUE  OFF OFF "NEXUS_V2_CORE_ONLY=ON")

_expect_mode("linux-native-v2"      "Linux"       FALSE OFF OFF "UNIFIED")
_expect_mode("darwin-native-v2"     "Darwin"      FALSE OFF OFF "UNIFIED")
_expect_mode("windows-core-only"    "Windows"     FALSE OFF ON  "CORE_ONLY")
_expect_mode("linux-cross-core"     "Linux"       TRUE  OFF ON  "CORE_ONLY")
_expect_mode("watchos-v1-explicit"  "watchOS"     FALSE ON  OFF "V1_LEGACY")
_expect_mode("ios-v1-explicit"      "iOS"         FALSE ON  OFF "V1_LEGACY")
_expect_mode("android-v1-explicit"  "Android"     FALSE ON  OFF "V1_LEGACY")

# Real top-level `cmake -S <repo> -B <scratch>` refusal tests (no network, no compilation):
if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    set(_scratch_base "$ENV{TMPDIR}/nexus-v2-guard-test")
elseif(DEFINED ENV{TEMP} AND NOT "$ENV{TEMP}" STREQUAL "")
    set(_scratch_base "$ENV{TEMP}/nexus-v2-guard-test")
else()
    set(_scratch_base "/tmp/nexus-v2-guard-test")
endif()

function(_expect_real_cmake_refuse case_name sys_name expected_substr)
    set(_bdir "${_scratch_base}/${case_name}")
    file(REMOVE_RECURSE "${_bdir}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -S "${REPO_ROOT}" -B "${_bdir}" "-DCMAKE_SYSTEM_NAME=${sys_name}"
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err
    )
    file(REMOVE_RECURSE "${_bdir}")
    set(_combined "${_out}\n${_err}")
    if(_rc EQUAL 0)
        message(FATAL_ERROR "FAIL (real-cmake-${case_name}): expected non-zero exit, got 0\n${_combined}")
    endif()
    string(FIND "${_combined}" "${expected_substr}" _pos)
    if(_pos EQUAL -1)
        message(FATAL_ERROR "FAIL (real-cmake-${case_name}): output missing '${expected_substr}'\n${_combined}")
    endif()
    message(STATUS "PASS (real-cmake-${case_name}): exited ${_rc} with guard message")
endfunction()

_expect_real_cmake_refuse("fictional-os" "FictionalOS" "NEXUS_V2_CORE_ONLY=ON")
_expect_real_cmake_refuse("watchos"      "watchOS"     "NEXUS_V1_LEGACY=ON")
_expect_real_cmake_refuse("ios"          "iOS"         "NEXUS_V1_LEGACY=ON")
_expect_real_cmake_refuse("windows"      "Windows"     "NEXUS_V2_CORE_ONLY=ON")

file(REMOVE_RECURSE "${_scratch_base}")
message(STATUS "v2_target_guard_test: all 18 checks passed (14 unit + 4 real cmake configure refusals)")
