# Verifies build-ci-provenance.md H5 + fable-whole.md H25:
# 1. Subdirectories with their own CMakeLists.txt (and engine/) are NOT skipped by app_size.cmake.
# 2. String literals containing "/*" or "//" do NOT enter block-comment mode or hide following code lines.
# 3. Untracked production subdirectories are refused when checking against budget.txt.
# 4. Over-budget planted files are refused with "past its budget" / "past its row".
# Runs via `cmake -P` (zero compilation, scratch dir cleaned up).

if(NOT DEFINED REPO_ROOT)
    get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()

set(_size_script "${REPO_ROOT}/app/cmake/app_size.cmake")

if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    set(_scratch "$ENV{TMPDIR}/nexus-app-size-test")
elseif(DEFINED ENV{TEMP} AND NOT "$ENV{TEMP}" STREQUAL "")
    set(_scratch "$ENV{TEMP}/nexus-app-size-test")
else()
    set(_scratch "/tmp/nexus-app-size-test")
endif()

file(REMOVE_RECURSE "${_scratch}")

# --- Case 1 (H5): subdir with its own CMakeLists.txt + engine/ + nested tests/ excluded ---
set(_case1 "${_scratch}/case1")
file(MAKE_DIRECTORY "${_case1}/fictional_layer/tests")
file(MAKE_DIRECTORY "${_case1}/engine")
file(WRITE "${_case1}/fictional_layer/CMakeLists.txt" "# standalone layer\n")
file(WRITE "${_case1}/fictional_layer/foo.cpp"
    "int a = 1;\nint b = 2;\nint c = 3;\nint d = 4;\nint e = 5;\n")
file(WRITE "${_case1}/fictional_layer/tests/foo_test.cpp"
    "int ignored_test_line_1 = 1;\nint ignored_test_line_2 = 2;\n")
file(WRITE "${_case1}/engine/main.cpp"
    "int eng1 = 1;\nint eng2 = 2;\n")

execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${_case1}" -DEXPECT=7 -P "${_size_script}"
    RESULT_VARIABLE _rc1
    OUTPUT_VARIABLE _out1
    ERROR_VARIABLE _err1
)
if(NOT _rc1 EQUAL 0)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (H5 subdir-with-CMakeLists-and-engine): expected 7 lines, rc=${_rc1}\n${_out1}\n${_err1}")
endif()
message(STATUS "PASS (H5 subdir-with-CMakeLists-and-engine): counted 7 lines as expected")

# --- Case 2 (H25): string literal containing "/*" must NOT hide following code ---
set(_case2 "${_scratch}/case2")
file(MAKE_DIRECTORY "${_case2}/fictional_lit")
file(WRITE "${_case2}/fictional_lit/bar.cpp"
    "const char* pat = \"/*\";\nint x = 1;\nint y = 2;\nint z = 3;\n// real comment\nint w = 4;\n")

execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${_case2}" -DEXPECT=5 -P "${_size_script}"
    RESULT_VARIABLE _rc2
    OUTPUT_VARIABLE _out2
    ERROR_VARIABLE _err2
)
if(NOT _rc2 EQUAL 0)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (H25 string-literal-block-comment): expected 5 lines, rc=${_rc2}\n${_out2}\n${_err2}")
endif()
message(STATUS "PASS (H25 string-literal-block-comment): counted 5 lines as expected")

# --- Case 3: untracked subdir with code must be refused against budget.txt ---
set(_case3 "${_scratch}/case3")
file(MAKE_DIRECTORY "${_case3}/tracked_layer")
file(MAKE_DIRECTORY "${_case3}/untracked_layer")
file(WRITE "${_case3}/budget.txt" "tracked_layer 50\n")
file(WRITE "${_case3}/tracked_layer/a.cpp" "int a = 1;\n")
file(WRITE "${_case3}/untracked_layer/b.cpp" "int b = 2;\n")

execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${_case3}" -P "${_size_script}"
    RESULT_VARIABLE _rc3
    OUTPUT_VARIABLE _out3
    ERROR_VARIABLE _err3
)
if(_rc3 EQUAL 0)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (untracked-dir-refusal): expected non-zero exit for untracked_layer, got 0\n${_out3}\n${_err3}")
endif()
set(_c3_all "${_out3}\n${_err3}")
string(FIND "${_c3_all}" "untracked_layer" _p3)
if(_p3 EQUAL -1)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (untracked-dir-refusal): error did not name untracked_layer:\n${_c3_all}")
endif()
message(STATUS "PASS (untracked-dir-refusal): refused untracked_layer as expected")

# --- Case 4: over-budget planted file must be refused AND print exact replacement line ---
set(_case4 "${_scratch}/case4")
file(MAKE_DIRECTORY "${_case4}/fictional_over")
file(WRITE "${_case4}/budget.txt" "fictional_over 3\n")
file(WRITE "${_case4}/fictional_over/c.cpp" "int a = 1;\nint b = 2;\nint c = 3;\nint d = 4;\n")

execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${_case4}" -P "${_size_script}"
    RESULT_VARIABLE _rc4
    OUTPUT_VARIABLE _out4
    ERROR_VARIABLE _err4
)
if(_rc4 EQUAL 0)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (over-budget-refusal): expected non-zero exit, got 0\n${_out4}\n${_err4}")
endif()
set(_c4_all "${_out4}\n${_err4}")
string(FIND "${_c4_all}" "fictional_over 4" _p4)
if(_p4 EQUAL -1)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (over-budget-refusal): error did not print exact replacement line 'fictional_over 4':\n${_c4_all}")
endif()
message(STATUS "PASS (over-budget-refusal): refused over-budget fictional_over and printed 'fictional_over 4'")

# --- Case 5: multiline raw string R"star( ... /* ... // ... )star" must NOT start comments or hide code ---
set(_case5 "${_scratch}/case5")
file(MAKE_DIRECTORY "${_case5}/fictional_raw")
file(WRITE "${_case5}/fictional_raw/raw.cpp"
    "const char* src = R\"star(\n/* not a block comment\n// not a line comment\n\ndef f(): return 1\n)star\";\nint after1 = 1;\n// real comment\nint after2 = 2;\n")

# Counted non-blank lines:
# 1: const char* src = R"star(
# 2: /* not a block comment
# 3: // not a line comment
# (blank line skipped)
# 4: def f(): return 1
# 5: )star";
# 6: int after1 = 1;
# (real comment skipped)
# 7: int after2 = 2;
execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${_case5}" -DEXPECT=7 -P "${_size_script}"
    RESULT_VARIABLE _rc5
    OUTPUT_VARIABLE _out5
    ERROR_VARIABLE _err5
)
if(NOT _rc5 EQUAL 0)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (multiline-raw-string): expected 7 lines, rc=${_rc5}\n${_out5}\n${_err5}")
endif()
message(STATUS "PASS (multiline-raw-string): counted 7 lines as expected")

# --- Case 6: budget.txt with per-directory rows only (no total line) passes and computes dynamic total ---
set(_case6 "${_scratch}/case6")
file(MAKE_DIRECTORY "${_case6}/alpha")
file(MAKE_DIRECTORY "${_case6}/beta")
file(WRITE "${_case6}/budget.txt" "alpha 2\nbeta 3\n")
file(WRITE "${_case6}/alpha/a.cpp" "int a1 = 1;\nint a2 = 2;\n")
file(WRITE "${_case6}/beta/b.cpp" "int b1 = 1;\nint b2 = 2;\nint b3 = 3;\n")

execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${_case6}" -P "${_size_script}"
    RESULT_VARIABLE _rc6
    OUTPUT_VARIABLE _out6
    ERROR_VARIABLE _err6
)
if(NOT _rc6 EQUAL 0)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (no-total-line-pass): expected exit 0, got ${_rc6}\n${_out6}\n${_err6}")
endif()
set(_c6_all "${_out6}\n${_err6}")
string(FIND "${_c6_all}" "of its budget of 5" _p6)
if(_p6 EQUAL -1)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (no-total-line-pass): expected dynamic total budget of 5 in output:\n${_c6_all}")
endif()
message(STATUS "PASS (no-total-line-pass): passed with per-dir rows only and computed total=5")

# --- Case 7: standalone total number line in budget.txt must be refused ---
set(_case7 "${_scratch}/case7")
file(MAKE_DIRECTORY "${_case7}/alpha")
file(WRITE "${_case7}/budget.txt" "10\nalpha 2\n")
file(WRITE "${_case7}/alpha/a.cpp" "int a1 = 1;\n")

execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${_case7}" -P "${_size_script}"
    RESULT_VARIABLE _rc7
    OUTPUT_VARIABLE _out7
    ERROR_VARIABLE _err7
)
if(_rc7 EQUAL 0)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (reject-stale-total-line): expected non-zero exit for standalone total line, got 0\n${_out7}\n${_err7}")
endif()
message(STATUS "PASS (reject-stale-total-line): refused standalone total line as expected")

file(REMOVE_RECURSE "${_scratch}")
message(STATUS "app_size_test: all 7 checks passed")
