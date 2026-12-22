# BINARY holds no Prax (roadmap row 4.3): no symbol of Prax's C interface (pr followed by a capital: prUiFrame,
# prKitTabStrip, ...), defined or called, in its symbol table. The application module must pass it: only the window
# module (application_window) holds Prax, and only the window role loads it. Run on the window module, it must fail
# (its reversed witness). NM is the toolchain's nm (CMAKE_NM).
cmake_minimum_required(VERSION 3.20)
foreach(var NM BINARY)
    if(NOT DEFINED ${var} OR "${${var}}" STREQUAL "")
        message(FATAL_ERROR "no_prax_check: ${var} is not set")
    endif()
endforeach()
execute_process(COMMAND "${NM}" "${BINARY}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "no_prax_check: ${NM} ${BINARY} failed (${status}): ${err}")
endif()
string(REGEX MATCHALL "[ \t]_?pr[A-Z][A-Za-z0-9_]*\n" found "${out}")
list(LENGTH found count)
if(count GREATER 0)
    list(SUBLIST found 0 5 first)
    string(REPLACE "\n" "" first "${first}")
    # A plain message first, on one line: CMake wraps an error's text into lines, so the reversed
    # witness's PASS_REGULAR_EXPRESSION ("holds Prax: [1-9]") could fall across a line break with a long BINARY path.
    message("no_prax_check holds Prax: ${count} symbols")
    message(FATAL_ERROR "no_prax_check: ${BINARY} holds Prax: ${count} symbols, such as ${first}")
endif()
message("no_prax_check: ${BINARY} holds no Prax symbol")
