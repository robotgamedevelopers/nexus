cmake_minimum_required(VERSION 3.28)
foreach(v ROOT WORK)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "macos_local_signing:FAIL ${v} is not set")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/sign" "${WORK}/b1" "${WORK}/b2" "${WORK}/b3" "${WORK}/ro_home")

file(WRITE "${WORK}/probe.cmake" [=[
cmake_minimum_required(VERSION 3.28)
set(CMAKE_BINARY_DIR "${BIN_DIR}")
set(NEXUS_LOCAL_SIGN_DIR "${SIGN_DIR}" CACHE PATH "" FORCE)
set(NEXUS_MAC_SIGN_IDENTITY "auto" CACHE STRING "" FORCE)
set(NEXUS_MAC_SIGN_TRY_APPLE_DEV OFF CACHE BOOL "" FORCE)
set(NEXUS_TEST_AUTHENTICATOR OFF CACHE BOOL "" FORCE)
include("${ROOT}/cmake/macos_signing.cmake")
if(NEXUS_MAC_SIGN STREQUAL "-" OR NEXUS_MAC_SIGN_KEYCHAIN STREQUAL "" OR NEXUS_SIGN_REQUIREMENT STREQUAL "")
    message(FATAL_ERROR "macos_local_signing:FAIL expected persistent local signer, got sign='${NEXUS_MAC_SIGN}' kc='${NEXUS_MAC_SIGN_KEYCHAIN}'")
endif()
file(COPY_FILE /usr/bin/true "${OUT_BIN}")
execute_process(COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" --keychain "${NEXUS_MAC_SIGN_KEYCHAIN}"
    --identifier "${NEXUS_SIGN_ID}" --timestamp=none "-r=${NEXUS_SIGN_REQUIREMENT}" "${OUT_BIN}"
    RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "macos_local_signing:FAIL codesign failed: ${err}")
endif()
file(WRITE "${OUT_INFO}" "${NEXUS_MAC_SIGN}\n${NEXUS_MAC_SIGN_KEYCHAIN}\n${NEXUS_SIGN_REQUIREMENT}\n")
]=])

# 1. Two independent builds sharing NEXUS_LOCAL_SIGN_DIR must reuse the same persistent cert hash & requirement.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CI --unset=GITHUB_ACTIONS --unset=NEXUS_TEST_AUTHENTICATOR
        "${CMAKE_COMMAND}" "-DROOT=${ROOT}" "-DBIN_DIR=${WORK}/b1" "-DSIGN_DIR=${WORK}/sign"
        "-DOUT_BIN=${WORK}/b1/prog1" "-DOUT_INFO=${WORK}/out1.txt" -P "${WORK}/probe.cmake"
    RESULT_VARIABLE rc1 OUTPUT_VARIABLE o1 ERROR_VARIABLE e1)
if(NOT rc1 EQUAL 0)
    message(FATAL_ERROR "macos_local_signing:FAIL run 1 failed:\n${o1}\n${e1}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CI --unset=GITHUB_ACTIONS --unset=NEXUS_TEST_AUTHENTICATOR
        "${CMAKE_COMMAND}" "-DROOT=${ROOT}" "-DBIN_DIR=${WORK}/b2" "-DSIGN_DIR=${WORK}/sign"
        "-DOUT_BIN=${WORK}/b2/prog2" "-DOUT_INFO=${WORK}/out2.txt" -P "${WORK}/probe.cmake"
    RESULT_VARIABLE rc2 OUTPUT_VARIABLE o2 ERROR_VARIABLE e2)
if(NOT rc2 EQUAL 0)
    message(FATAL_ERROR "macos_local_signing:FAIL run 2 failed:\n${o2}\n${e2}")
endif()

file(STRINGS "${WORK}/out1.txt" info1)
file(STRINGS "${WORK}/out2.txt" info2)
if(NOT info1 STREQUAL info2)
    message(FATAL_ERROR "macos_local_signing:FAIL builds did not reuse the same identity:\n  1: ${info1}\n  2: ${info2}")
endif()
list(GET info1 0 cert_hash)
list(GET info1 1 kc_path)
list(GET info1 2 req)
string(LENGTH "${cert_hash}" hash_len)
if(NOT hash_len EQUAL 40 OR NOT cert_hash MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "macos_local_signing:FAIL expected 40-hex cert hash, got '${cert_hash}'")
endif()
set(expected_req "designated => identifier \"com.robotgamedevelopers.nexus\" and certificate root = H\"${cert_hash}\"")
if(NOT req STREQUAL expected_req)
    message(FATAL_ERROR "macos_local_signing:FAIL unexpected requirement '${req}'")
endif()

# Verify two distinct signed binaries pass strict verification AND the identical certificate root requirement.
string(REGEX REPLACE "^designated => " "" verify_req "${req}")
foreach(bin "${WORK}/b1/prog1" "${WORK}/b2/prog2")
    execute_process(COMMAND /usr/bin/codesign --verify --strict -R "=${verify_req}" "${bin}"
        RESULT_VARIABLE vc ERROR_VARIABLE ve)
    if(NOT vc EQUAL 0)
        message(FATAL_ERROR "macos_local_signing:FAIL verification of ${bin} failed: ${ve}")
    endif()
endforeach()

# Check permissions on dir (0700) and pass file (0600).
find_program(NEXUS_PYTHON3 python3 REQUIRED)
execute_process(COMMAND "${NEXUS_PYTHON3}" -c "import os,sys; print(oct(os.stat(sys.argv[1]).st_mode & 0o777)[2:])" "${WORK}/sign"
    OUTPUT_VARIABLE dir_mode OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND "${NEXUS_PYTHON3}" -c "import os,sys; print(oct(os.stat(sys.argv[1]).st_mode & 0o777)[2:])" "${WORK}/sign/pass"
    OUTPUT_VARIABLE pass_mode OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT dir_mode STREQUAL "700" OR NOT pass_mode STREQUAL "600")
    message(FATAL_ERROR "macos_local_signing:FAIL unexpected modes dir=${dir_mode} pass=${pass_mode}")
endif()

# 2. When HOME is read-only/unwritable, default fallback uses CMAKE_BINARY_DIR/.nexus-signing.
execute_process(COMMAND /bin/chmod 500 "${WORK}/ro_home" RESULT_VARIABLE ch_rc)
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CI --unset=GITHUB_ACTIONS "HOME=${WORK}/ro_home"
        "${CMAKE_COMMAND}" "-DROOT=${ROOT}" "-DBIN_DIR=${WORK}/b3" "-DSIGN_DIR="
        "-DOUT_BIN=${WORK}/b3/prog3" "-DOUT_INFO=${WORK}/out3.txt" -P "${WORK}/probe.cmake"
    RESULT_VARIABLE rc3 OUTPUT_VARIABLE o3 ERROR_VARIABLE e3)
execute_process(COMMAND /bin/chmod 700 "${WORK}/ro_home" RESULT_VARIABLE ch_rc2)
if(NOT rc3 EQUAL 0)
    message(FATAL_ERROR "macos_local_signing:FAIL read-only HOME fallback failed:\n${o3}\n${e3}")
endif()
if(NOT EXISTS "${WORK}/b3/.nexus-signing/macos-signing.keychain-db")
    message(FATAL_ERROR "macos_local_signing:FAIL expected fallback keychain under b3/.nexus-signing")
endif()

file(REMOVE_RECURSE "${WORK}")
message(STATUS "macos_local_signing: verified persistent local signer (${cert_hash}), cross-build reuse, and fallback")
