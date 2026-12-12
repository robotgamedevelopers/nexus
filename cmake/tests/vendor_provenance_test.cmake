# Verifies build-ci-provenance.md L1, L2 & fable-whole.md L12:
#   - Real core/vendor/ passes exhaustive vendor_provenance_check.cmake.
#   - Planted bad inputs (using made-up vendor names only) are refused loudly, including unlisted extra files.
# Runs via `cmake -P` (zero compilation, scratch dir cleaned up).

if(NOT DEFINED REPO_ROOT)
    get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()

set(_check "${REPO_ROOT}/cmake/vendor_provenance_check.cmake")

# 1. Real core/vendor/ must pass
execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DVENDOR_ROOT=${REPO_ROOT}/core/vendor" -P "${_check}"
    RESULT_VARIABLE _rc_real
    OUTPUT_VARIABLE _out_real
    ERROR_VARIABLE _err_real
)
if(NOT _rc_real EQUAL 0)
    message(FATAL_ERROR "FAIL (real core/vendor): rc=${_rc_real}\n${_out_real}\n${_err_real}")
endif()
message(STATUS "PASS (real core/vendor): ${_out_real}")

if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    set(_scratch "$ENV{TMPDIR}/nexus-vendor-prov-test")
elseif(DEFINED ENV{TEMP} AND NOT "$ENV{TEMP}" STREQUAL "")
    set(_scratch "$ENV{TEMP}/nexus-vendor-prov-test")
else()
    set(_scratch "/tmp/nexus-vendor-prov-test")
endif()

file(REMOVE_RECURSE "${_scratch}")

function(_expect_fail case_name vroot expected_substr)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DVENDOR_ROOT=${vroot}" -P "${_check}"
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err
    )
    set(_all "${_out}\n${_err}")
    if(_rc EQUAL 0)
        file(REMOVE_RECURSE "${_scratch}")
        message(FATAL_ERROR "FAIL (${case_name}): expected non-zero exit, got 0\n${_all}")
    endif()
    string(FIND "${_all}" "${expected_substr}" _pos)
    if(_pos EQUAL -1)
        file(REMOVE_RECURSE "${_scratch}")
        message(FATAL_ERROR "FAIL (${case_name}): output missing '${expected_substr}'\n${_all}")
    endif()
    message(STATUS "PASS (${case_name}): refused as expected")
endfunction()

# 2. Planted 63-hex truncated SHA-256 (made-up vendor name)
set(_c1 "${_scratch}/c1")
file(MAKE_DIRECTORY "${_c1}/fictional_crypto")
file(WRITE "${_c1}/fictional_crypto/VENDOR.txt"
    "Upstream: FictionalCrypto 1.0 (https://example.invalid/fictional)\n"
    "SHA-256:  0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde\n"
    "License:  MIT\n")
_expect_fail("truncated-63-hex-sha256" "${_c1}" "len=63, expected 64")

# 3. Planted directory missing VENDOR.txt
set(_c2 "${_scratch}/c2")
file(MAKE_DIRECTORY "${_c2}/fictional_missing")
file(WRITE "${_c2}/fictional_missing/foo.c" "int x = 1;\n")
_expect_fail("missing-vendor-txt" "${_c2}" "fictional_missing: missing VENDOR.txt")

# 4. Planted File-SHA-256 mismatch
set(_c3 "${_scratch}/c3")
file(MAKE_DIRECTORY "${_c3}/fictional_mismatch")
file(WRITE "${_c3}/fictional_mismatch/foo.c" "int x = 1;\n")
file(WRITE "${_c3}/fictional_mismatch/VENDOR.txt"
    "Upstream: FictionalLib 1.0 (https://example.invalid/lib)\n"
    "License:  MIT\n"
    "File-SHA-256: 0000000000000000000000000000000000000000000000000000000000000000 foo.c\n")
_expect_fail("file-sha256-mismatch" "${_c3}" "File-SHA-256 mismatch")

# 5. Planted missing License: field
set(_c4 "${_scratch}/c4")
file(MAKE_DIRECTORY "${_c4}/fictional_nolicense")
file(WRITE "${_c4}/fictional_nolicense/VENDOR.txt"
    "Upstream: FictionalLib 1.0 (https://example.invalid/lib)\n"
    "SHA-256:  0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n")
_expect_fail("missing-license" "${_c4}" "missing License: field")

# 6. Planted listed file/glob that matches nothing
set(_c5 "${_scratch}/c5")
file(MAKE_DIRECTORY "${_c5}/fictional_badglob")
file(WRITE "${_c5}/fictional_badglob/VENDOR.txt"
    "Upstream: FictionalLib 1.0 (https://example.invalid/lib)\n"
    "License:  MIT\n"
    "SHA-256:  0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n"
    "\nVendored files:\n  nonexistent_*.c\n")
_expect_fail("unmatched-listed-glob" "${_c5}" "matched nothing")

# 7. Planted unlisted extra file under a made-up vendor dir (exhaustive File-SHA-256 guard)
set(_c6 "${_scratch}/c6")
file(MAKE_DIRECTORY "${_c6}/fictional_unlisted")
file(WRITE "${_c6}/fictional_unlisted/good.c" "int ok = 1;\n")
file(WRITE "${_c6}/fictional_unlisted/fictional_extra.c" "int sneaky = 2;\n")
file(SHA256 "${_c6}/fictional_unlisted/good.c" _good_h)
file(WRITE "${_c6}/fictional_unlisted/VENDOR.txt"
    "Upstream: FictionalLib 1.0 (https://example.invalid/lib)\n"
    "License:  MIT\n"
    "File-SHA-256: ${_good_h} good.c\n")
_expect_fail("unlisted-extra-file" "${_c6}" "unlisted file 'fictional_extra.c' has no File-SHA-256 entry")

# 8. Planted unlisted dotfile under a made-up vendor dir
set(_c7 "${_scratch}/c7")
file(MAKE_DIRECTORY "${_c7}/fictional_dot")
file(WRITE "${_c7}/fictional_dot/good.c" "int ok = 1;
")
file(WRITE "${_c7}/fictional_dot/.fictional_hidden" "hidden payload
")
file(SHA256 "${_c7}/fictional_dot/good.c" _good_dot_h)
file(WRITE "${_c7}/fictional_dot/VENDOR.txt"
    "Upstream: FictionalLib 1.0 (https://example.invalid/lib)
"
    "License:  MIT
"
    "File-SHA-256: ${_good_dot_h} good.c
")
_expect_fail("unlisted-dotfile" "${_c7}" "unlisted file '.fictional_hidden' has no File-SHA-256 entry")

# 9. Planted symlink inside a made-up vendor dir (skip symlink creation only if OS denies unprivileged symlinks)
set(_c8 "${_scratch}/c8")
file(MAKE_DIRECTORY "${_c8}/fictional_symlink")
file(WRITE "${_c8}/fictional_symlink/good.c" "int ok = 1;
")
file(SHA256 "${_c8}/fictional_symlink/good.c" _good_sym_h)
file(WRITE "${_c8}/fictional_symlink/VENDOR.txt"
    "Upstream: FictionalLib 1.0 (https://example.invalid/lib)
"
    "License:  MIT
"
    "File-SHA-256: ${_good_sym_h} good.c
")
file(CREATE_LINK "${_c8}/fictional_symlink/good.c" "${_c8}/fictional_symlink/fictional_link.c"
     RESULT _sym_rc SYMBOLIC)
if(_sym_rc EQUAL 0)
    _expect_fail("forbidden-symlink" "${_c8}" "forbidden symlink 'fictional_link.c'")
else()
    message(STATUS "SKIP (forbidden-symlink): OS denied unprivileged symlink creation (${_sym_rc})")
endif()

# 10. Planted File-SHA-256 path traversal outside the vendor directory
set(_c9 "${_scratch}/c9")
file(MAKE_DIRECTORY "${_c9}/fictional_trav")
file(WRITE "${_c9}/outside_secret.txt" "outside payload\n")
file(SHA256 "${_c9}/outside_secret.txt" _outside_h)
file(WRITE "${_c9}/fictional_trav/VENDOR.txt"
    "Upstream: FictionalLib 1.0 (https://example.invalid/lib)\n"
    "License:  MIT\n"
    "File-SHA-256: ${_outside_h} ../outside_secret.txt\n")
_expect_fail("path-traversal-file-sha256" "${_c9}" "escapes vendor directory")

# 11. Planted listed glob escaping the vendor directory
set(_c10 "${_scratch}/c10")
file(MAKE_DIRECTORY "${_c10}/fictional_glob_trav")
file(WRITE "${_c10}/fictional_glob_trav/VENDOR.txt"
    "Upstream: FictionalLib 1.0 (https://example.invalid/lib)\n"
    "License:  MIT\n"
    "SHA-256:  0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n"
    "\nVendored files:\n  ../outside_secret.txt\n")
_expect_fail("path-traversal-glob" "${_c10}" "escapes vendor directory")

file(REMOVE_RECURSE "${_scratch}")
message(STATUS "vendor_provenance_test: all 11 checks passed (1 real + 10 planted negative controls)")
