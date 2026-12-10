# build_unit_core_packing: honest line-packing ratchet for core/ (build-ci-provenance.md H4, fable-whole.md H26).
# Detects statement-packed lines that compress code to game core/budget.txt:
#   1. >= 2 semicolons on one line outside a `for (...)` header (after stripping comments and string/char literals),
#   2. `}` followed on the same line by code that opens/runs another statement or function (excluding `else`, `catch`,
#      `while`, `;`, `,`, `)`, `]`, `}`),
#   3. lines over 160 characters (raw length).
#
# Usage:
#   cmake -DROOT=<core> -P core_packing_check.cmake
#   cmake -DROOT=<dir> -DMAX_PACKED=<n> -P core_packing_check.cmake
cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED ROOT OR NOT IS_DIRECTORY "${ROOT}")
    message(FATAL_ERROR "build_unit_core_packing: ROOT ('${ROOT}') is not a directory")
endif()

if(NOT DEFINED MAX_PACKED)
    set(baseline_file "${ROOT}/cmake/core_packing_baseline.txt")
    if(NOT EXISTS "${baseline_file}")
        message(FATAL_ERROR "build_unit_core_packing: missing ${baseline_file} and MAX_PACKED not set")
    endif()
    file(STRINGS "${baseline_file}" base_lines REGEX "^[0-9]+$")
    list(LENGTH base_lines n)
    if(NOT n EQUAL 1)
        message(FATAL_ERROR "build_unit_core_packing: ${baseline_file} must hold one integer baseline")
    endif()
    set(MAX_PACKED ${base_lines})
endif()

file(GLOB_RECURSE all_files RELATIVE "${ROOT}"
    "${ROOT}/*.c" "${ROOT}/*.cc" "${ROOT}/*.cpp" "${ROOT}/*.h" "${ROOT}/*.hpp" "${ROOT}/*.mm")
list(SORT all_files)

set(sources "")
foreach(rel IN LISTS all_files)
    if(rel MATCHES "^(tests|models|cmake|vendor|gen|fuzz)/")
        continue()
    endif()
    list(APPEND sources "${rel}")
endforeach()

list(LENGTH sources file_count)
if(file_count EQUAL 0)
    message(FATAL_ERROR "build_unit_core_packing: no source files under ${ROOT}")
endif()

set(packed_total 0)
set(multi_semi_count 0)
set(brace_runon_count 0)
set(long_line_count 0)
set(examples "")
set(example_count 0)

foreach(rel IN LISTS sources)
    file(READ "${ROOT}/${rel}" content)
    # Strip block comments /* ... */ preserving newlines so line numbers stay exact.
    # Replace non-newline chars inside /* ... */? Fast approach: split by lines with simple block-comment tracking.
    string(REPLACE "\r\n" "\n" content "${content}")
    string(REPLACE ";" "__SEMI__" content "${content}")
    string(REPLACE "\n" ";" raw_lines "${content}")

    set(in_block_comment FALSE)
    set(lineno 0)
    foreach(line IN LISTS raw_lines)
        math(EXPR lineno "${lineno} + 1")
        string(REPLACE "__SEMI__" ";" raw "${line}")
        string(LENGTH "${raw}" raw_len)

        # Strip block comments, line comments, and string/char literals on this line.
        set(clean "${raw}")
        if(in_block_comment)
            if(clean MATCHES "^.*\\*/(.*)$")
                set(clean "${CMAKE_MATCH_1}")
                set(in_block_comment FALSE)
            else()
                set(clean "")
            endif()
        endif()
        # Strip inline /* ... */ pairs
        while(clean MATCHES "/\\*.*\\*/")
            string(REGEX REPLACE "/\\*[^*]*\\*+([^/*][^*]*\\*+)*/" " " next_clean "${clean}")
            if(next_clean STREQUAL clean)
                break()
            endif()
            set(clean "${next_clean}")
        endwhile()
        # Check for unclosed /* on this line (outside strings - approximate after removing quoted strings first)
        string(REGEX REPLACE "\"([^\"\\\\]|\\\\.)*\"" "\"\"" clean "${clean}")
        string(REGEX REPLACE "'([^'\\\\]|\\\\.)*'" "''" clean "${clean}")
        if(clean MATCHES "^(.*)//.*$")
            set(clean "${CMAKE_MATCH_1}")
        endif()
        if(clean MATCHES "^(.*)/\\*.*$")
            set(clean "${CMAKE_MATCH_1}")
            set(in_block_comment TRUE)
        endif()

        set(is_packed FALSE)
        set(reason "")

        # Rule 1: line length > 160 (ignore pure comment lines)
        string(STRIP "${clean}" trimmed)
        if(raw_len GREATER 160 AND NOT trimmed STREQUAL "")
            set(is_packed TRUE)
            math(EXPR long_line_count "${long_line_count} + 1")
            set(reason "len=${raw_len}>160")
        endif()

        # Rule 2: >= 2 semicolons outside a `for (...)` header
        set(no_for "${clean}")
        string(REGEX REPLACE "(^|[^A-Za-z0-9_])for[ \t]*\\([^()]*\\)" "\\1for()" no_for "${no_for}")
        string(LENGTH "${no_for}" len_before)
        string(REPLACE ";" "" no_semi "${no_for}")
        string(LENGTH "${no_semi}" len_after)
        math(EXPR semi_n "${len_before} - ${len_after}")
        if(semi_n GREATER 1)
            set(is_packed TRUE)
            math(EXPR multi_semi_count "${multi_semi_count} + 1")
            if(reason STREQUAL "")
                set(reason "semis=${semi_n}")
            else()
                set(reason "${reason},semis=${semi_n}")
            endif()
        endif()

        # Rule 3: `}` followed by another statement/declaration on the same line
        if(clean MATCHES "\\}[ \t]+([A-Za-z_])")
            set(after_tok "${CMAKE_MATCH_1}")
            if(NOT clean MATCHES "\\}[ \t]+(else|catch|while)($|[^A-Za-z0-9_])")
                set(is_packed TRUE)
                math(EXPR brace_runon_count "${brace_runon_count} + 1")
                if(reason STREQUAL "")
                    set(reason "brace-runon")
                else()
                    set(reason "${reason},brace-runon")
                endif()
            endif()
        endif()

        if(is_packed)
            math(EXPR packed_total "${packed_total} + 1")
            if(example_count LESS 10)
                set(examples "${examples}  ${rel}:${lineno} (${reason})\n")
                math(EXPR example_count "${example_count} + 1")
            endif()
        endif()
    endforeach()
endforeach()

message("build_unit_core_packing: ${packed_total} packed lines (${multi_semi_count} multi-stmt, ${brace_runon_count} brace-runon, ${long_line_count} >160 chars) in ${file_count} files (ratchet <= ${MAX_PACKED})")
if(packed_total GREATER MAX_PACKED)
    message(FATAL_ERROR "build_unit_core_packing: ${packed_total} packed lines exceeds ratchet of ${MAX_PACKED} (do not pack statements onto one line to fit core/budget.txt):\n${examples}")
endif()
