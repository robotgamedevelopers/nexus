cmake_minimum_required(VERSION 3.20)
foreach(v ROOT WORK)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "core_macos_signing:FAIL ${v} is not set")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY
    "${WORK}/sign" "${WORK}/b1" "${WORK}/b2" "${WORK}/b3"
    "${WORK}/ro_home" "${WORK}/locked_sign" "${WORK}/b_lock"
    "${WORK}/partial_kc" "${WORK}/b_pkc"
    "${WORK}/partial_pf" "${WORK}/b_ppf"
    "${WORK}/partial_fp" "${WORK}/b_pfp"
    "${WORK}/bad_pass" "${WORK}/b_bp"
    "${WORK}/bad_fp" "${WORK}/b_bfp"
    "${WORK}/partial_home/.nexus/signing" "${WORK}/b_phome")

file(WRITE "${WORK}/probe.cmake" [=[
cmake_minimum_required(VERSION 3.20)
set(CMAKE_BINARY_DIR "${BIN_DIR}")
set(NEXUS_LOCAL_SIGN_DIR "${SIGN_DIR}" CACHE PATH "" FORCE)
set(NEXUS_MAC_SIGN_IDENTITY "auto" CACHE STRING "" FORCE)
set(NEXUS_MAC_SIGN_TRY_APPLE_DEV OFF CACHE BOOL "" FORCE)
include("${ROOT}/cmake/macos_signing.cmake")
if(ALLOW_ADHOC)
    if(NOT NEXUS_MAC_SIGN STREQUAL "-" OR NOT NEXUS_MAC_SIGN_KEYCHAIN STREQUAL "" OR NOT NEXUS_SIGN_REQUIREMENT STREQUAL "")
        message(FATAL_ERROR "core_macos_signing:FAIL expected ad-hoc fallback, got sign='${NEXUS_MAC_SIGN}' kc='${NEXUS_MAC_SIGN_KEYCHAIN}'")
    endif()
    file(COPY_FILE /usr/bin/true "${OUT_BIN}")
    execute_process(COMMAND /usr/bin/codesign --force --sign - --identifier "${NEXUS_SIGN_ID}"
        --timestamp=none "${OUT_BIN}" RESULT_VARIABLE rc ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "core_macos_signing:FAIL ad-hoc fallback codesign failed: ${err}")
    endif()
else()
    if(NEXUS_MAC_SIGN STREQUAL "-" OR NEXUS_MAC_SIGN_KEYCHAIN STREQUAL "" OR NEXUS_SIGN_REQUIREMENT STREQUAL "")
        message(FATAL_ERROR "core_macos_signing:FAIL expected persistent local signer, got sign='${NEXUS_MAC_SIGN}' kc='${NEXUS_MAC_SIGN_KEYCHAIN}'")
    endif()
    file(COPY_FILE /usr/bin/true "${OUT_BIN}")
    execute_process(COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" --keychain "${NEXUS_MAC_SIGN_KEYCHAIN}"
        --identifier "${NEXUS_SIGN_ID}" --timestamp=none "-r=${NEXUS_SIGN_REQUIREMENT}" "${OUT_BIN}"
        RESULT_VARIABLE rc ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "core_macos_signing:FAIL codesign failed: ${err}")
    endif()
endif()
file(WRITE "${OUT_INFO}" "${NEXUS_MAC_SIGN}\n${NEXUS_MAC_SIGN_KEYCHAIN}\n${NEXUS_SIGN_REQUIREMENT}\n")
]=])

function(expect_adhoc_fallback case_name home_dir bin_dir sign_dir out_bin out_info expect_err)
    set(env_args --unset=CI --unset=GITHUB_ACTIONS "NEXUS_LOCAL_SIGN_LOCK_RETRIES=4")
    if(NOT "${home_dir}" STREQUAL "")
        list(APPEND env_args "HOME=${home_dir}")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env ${env_args}
            "${CMAKE_COMMAND}" "-DROOT=${ROOT}" "-DBIN_DIR=${bin_dir}" "-DSIGN_DIR=${sign_dir}"
            "-DOUT_BIN=${out_bin}" "-DOUT_INFO=${out_info}" "-DALLOW_ADHOC=ON" -P "${WORK}/probe.cmake"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "core_macos_signing:FAIL ${case_name} failed (${rc}):\n${out}\n${err}")
    endif()
    string(REGEX REPLACE "[ \t\r\n]+" " " norm_err "${err}")
    if(NOT norm_err MATCHES "${expect_err}" OR NOT norm_err MATCHES "signing ad hoc")
        message(FATAL_ERROR "core_macos_signing:FAIL ${case_name} missing warning (${expect_err}):\n${err}")
    endif()
endfunction()

# 1. Fresh creation & reuse across separate build dirs.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CI --unset=GITHUB_ACTIONS
        "${CMAKE_COMMAND}" "-DROOT=${ROOT}" "-DBIN_DIR=${WORK}/b1" "-DSIGN_DIR=${WORK}/sign"
        "-DOUT_BIN=${WORK}/b1/prog1" "-DOUT_INFO=${WORK}/out1.txt" -P "${WORK}/probe.cmake"
    RESULT_VARIABLE rc1 OUTPUT_VARIABLE o1 ERROR_VARIABLE e1)
if(NOT rc1 EQUAL 0)
    message(FATAL_ERROR "core_macos_signing:FAIL run 1 failed:\n${o1}\n${e1}")
endif()
if(NOT EXISTS "${WORK}/sign/cert-sha1")
    message(FATAL_ERROR "core_macos_signing:FAIL missing cert-sha1 in ${WORK}/sign")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CI --unset=GITHUB_ACTIONS
        "${CMAKE_COMMAND}" "-DROOT=${ROOT}" "-DBIN_DIR=${WORK}/b2" "-DSIGN_DIR=${WORK}/sign"
        "-DOUT_BIN=${WORK}/b2/prog2" "-DOUT_INFO=${WORK}/out2.txt" -P "${WORK}/probe.cmake"
    RESULT_VARIABLE rc2 OUTPUT_VARIABLE o2 ERROR_VARIABLE e2)
if(NOT rc2 EQUAL 0)
    message(FATAL_ERROR "core_macos_signing:FAIL run 2 failed:\n${o2}\n${e2}")
endif()

file(STRINGS "${WORK}/out1.txt" info1)
file(STRINGS "${WORK}/out2.txt" info2)
if(NOT info1 STREQUAL info2)
    message(FATAL_ERROR "core_macos_signing:FAIL builds did not reuse same identity:\n  1: ${info1}\n  2: ${info2}")
endif()
list(GET info1 0 cert_hash)
list(GET info1 2 req)
string(LENGTH "${cert_hash}" hash_len)
if(NOT hash_len EQUAL 40 OR NOT cert_hash MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "core_macos_signing:FAIL invalid cert hash '${cert_hash}'")
endif()
set(expected_req "designated => identifier \"com.robotgamedevelopers.nexus\" and certificate root = H\"${cert_hash}\"")
if(NOT req STREQUAL expected_req)
    message(FATAL_ERROR "core_macos_signing:FAIL unexpected requirement '${req}'")
endif()

string(REGEX REPLACE "^designated => " "" verify_req "${req}")
foreach(bin "${WORK}/b1/prog1" "${WORK}/b2/prog2")
    execute_process(COMMAND /usr/bin/codesign --verify --strict -R "=${verify_req}" "${bin}"
        RESULT_VARIABLE vc ERROR_VARIABLE ve)
    if(NOT vc EQUAL 0)
        message(FATAL_ERROR "core_macos_signing:FAIL verification of ${bin} failed: ${ve}")
    endif()
endforeach()

# 2. Read-only HOME without .nexus/signing falls back to build/.nexus-signing.
execute_process(COMMAND /bin/chmod 500 "${WORK}/ro_home")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CI --unset=GITHUB_ACTIONS "HOME=${WORK}/ro_home"
        "${CMAKE_COMMAND}" "-DROOT=${ROOT}" "-DBIN_DIR=${WORK}/b3" "-DSIGN_DIR="
        "-DOUT_BIN=${WORK}/b3/prog3" "-DOUT_INFO=${WORK}/out3.txt" -P "${WORK}/probe.cmake"
    RESULT_VARIABLE rc3 OUTPUT_VARIABLE o3 ERROR_VARIABLE e3)
execute_process(COMMAND /bin/chmod 700 "${WORK}/ro_home")
if(NOT rc3 EQUAL 0)
    message(FATAL_ERROR "core_macos_signing:FAIL read-only HOME fallback failed:\n${o3}\n${e3}")
endif()
if(NOT EXISTS "${WORK}/b3/.nexus-signing/macos-signing.keychain-db")
    message(FATAL_ERROR "core_macos_signing:FAIL missing fallback keychain in b3/.nexus-signing")
endif()

# 3. Pre-held empty .init.lock must NOT be deleted when a waiter times out.
file(MAKE_DIRECTORY "${WORK}/locked_sign/.init.lock")
expect_adhoc_fallback("lock timeout" "" "${WORK}/b_lock" "${WORK}/locked_sign"
    "${WORK}/b_lock/prog" "${WORK}/out_lock.txt" "timed out waiting for signing keychain lock")
if(NOT IS_DIRECTORY "${WORK}/locked_sign/.init.lock")
    message(FATAL_ERROR "core_macos_signing:FAIL timed-out waiter deleted pre-held .init.lock")
endif()
if(EXISTS "${WORK}/locked_sign/macos-signing.keychain-db" OR EXISTS "${WORK}/locked_sign/pass" OR EXISTS "${WORK}/locked_sign/cert-sha1")
    message(FATAL_ERROR "core_macos_signing:FAIL timed-out waiter wrote signing files under pre-held lock")
endif()

# 4. Partial initialization files are preserved untouched (never overwritten).
file(WRITE "${WORK}/partial_kc/macos-signing.keychain-db" "PREEXISTING_KEYCHAIN_SENTINEL")
expect_adhoc_fallback("partial keychain-only" "" "${WORK}/b_pkc" "${WORK}/partial_kc"
    "${WORK}/b_pkc/prog" "${WORK}/out_pkc.txt" "partial local signing initialization")
file(READ "${WORK}/partial_kc/macos-signing.keychain-db" pkc_after)
if(NOT pkc_after STREQUAL "PREEXISTING_KEYCHAIN_SENTINEL" OR EXISTS "${WORK}/partial_kc/pass" OR EXISTS "${WORK}/partial_kc/cert-sha1")
    message(FATAL_ERROR "core_macos_signing:FAIL partial keychain directory was modified")
endif()

file(WRITE "${WORK}/partial_pf/pass" "PREEXISTING_PASS_SENTINEL")
expect_adhoc_fallback("partial pass-only" "" "${WORK}/b_ppf" "${WORK}/partial_pf"
    "${WORK}/b_ppf/prog" "${WORK}/out_ppf.txt" "partial local signing initialization")
file(READ "${WORK}/partial_pf/pass" ppf_after)
if(NOT ppf_after STREQUAL "PREEXISTING_PASS_SENTINEL" OR EXISTS "${WORK}/partial_pf/macos-signing.keychain-db" OR EXISTS "${WORK}/partial_pf/cert-sha1")
    message(FATAL_ERROR "core_macos_signing:FAIL partial pass directory was modified")
endif()

file(WRITE "${WORK}/partial_fp/cert-sha1" "deadbeef")
expect_adhoc_fallback("partial cert-sha1-only" "" "${WORK}/b_pfp" "${WORK}/partial_fp"
    "${WORK}/b_pfp/prog" "${WORK}/out_pfp.txt" "partial local signing initialization")
file(READ "${WORK}/partial_fp/cert-sha1" pfp_after)
if(NOT pfp_after STREQUAL "deadbeef" OR EXISTS "${WORK}/partial_fp/macos-signing.keychain-db" OR EXISTS "${WORK}/partial_fp/pass")
    message(FATAL_ERROR "core_macos_signing:FAIL partial cert-sha1 directory was modified")
endif()

# 5. Partial files in default $HOME/.nexus/signing are preserved and must NOT spill into build/.nexus-signing.
file(WRITE "${WORK}/partial_home/.nexus/signing/macos-signing.keychain-db" "HOME_PARTIAL_SENTINEL")
expect_adhoc_fallback("partial HOME/.nexus/signing" "${WORK}/partial_home" "${WORK}/b_phome" ""
    "${WORK}/b_phome/prog" "${WORK}/out_phome.txt" "partial local signing initialization")
file(READ "${WORK}/partial_home/.nexus/signing/macos-signing.keychain-db" phome_after)
if(NOT phome_after STREQUAL "HOME_PARTIAL_SENTINEL" OR EXISTS "${WORK}/b_phome/.nexus-signing")
    message(FATAL_ERROR "core_macos_signing:FAIL partial HOME signing was clobbered or spilled into build dir")
endif()

# 6. Complete existing files whose unlock or fingerprint fails are preserved byte-for-byte.
file(COPY_FILE "${WORK}/sign/macos-signing.keychain-db" "${WORK}/bad_pass/macos-signing.keychain-db")
file(COPY_FILE "${WORK}/sign/cert-sha1" "${WORK}/bad_pass/cert-sha1")
file(WRITE "${WORK}/bad_pass/pass" "WRONG_PASS_SENTINEL")
file(SHA256 "${WORK}/bad_pass/macos-signing.keychain-db" bp_kc_sha_before)
expect_adhoc_fallback("unlock failure preservation" "" "${WORK}/b_bp" "${WORK}/bad_pass"
    "${WORK}/b_bp/prog" "${WORK}/out_bp.txt" "failed to unlock existing local signing keychain")
file(SHA256 "${WORK}/bad_pass/macos-signing.keychain-db" bp_kc_sha_after)
file(READ "${WORK}/bad_pass/pass" bp_pf_after)
if(NOT bp_kc_sha_before STREQUAL bp_kc_sha_after OR NOT bp_pf_after STREQUAL "WRONG_PASS_SENTINEL")
    message(FATAL_ERROR "core_macos_signing:FAIL existing keychain/pass modified after unlock failure")
endif()

file(COPY_FILE "${WORK}/sign/macos-signing.keychain-db" "${WORK}/bad_fp/macos-signing.keychain-db")
file(COPY_FILE "${WORK}/sign/pass" "${WORK}/bad_fp/pass")
file(WRITE "${WORK}/bad_fp/cert-sha1" "0000000000000000000000000000000000000000\n")
file(SHA256 "${WORK}/bad_fp/macos-signing.keychain-db" bfp_kc_sha_before)
expect_adhoc_fallback("fingerprint mismatch preservation" "" "${WORK}/b_bfp" "${WORK}/bad_fp"
    "${WORK}/b_bfp/prog" "${WORK}/out_bfp.txt" "local signing fingerprint mismatch")
file(SHA256 "${WORK}/bad_fp/macos-signing.keychain-db" bfp_kc_sha_after)
file(READ "${WORK}/bad_fp/cert-sha1" bfp_fp_after)
if(NOT bfp_kc_sha_before STREQUAL bfp_kc_sha_after OR NOT bfp_fp_after STREQUAL "0000000000000000000000000000000000000000\n")
    message(FATAL_ERROR "core_macos_signing:FAIL existing keychain/fingerprint modified after mismatch")
endif()

file(REMOVE_RECURSE "${WORK}")
message(STATUS "core_macos_signing: verified persistent local signer (${cert_hash}), cross-build reuse, fallback, lock preservation, and partial-init preservation")
