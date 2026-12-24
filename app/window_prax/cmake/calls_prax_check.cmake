# The window layer calls Prax (roadmap row 4.3): every name in SYMBOLS is an undefined symbol of ARCHIVE's objects, which
# only Prax defines. Run by ctest as app_window_prax_calls_prax. NM is the toolchain's nm (CMAKE_NM).
cmake_minimum_required(VERSION 3.20)

foreach(var NM ARCHIVE SYMBOLS)
    if(NOT DEFINED ${var} OR "${${var}}" STREQUAL "")
        message(FATAL_ERROR "calls_prax_check: ${var} is not set")
    endif()
endforeach()

# DEFINED_SYMBOLS=ON: each name is a C++ function the binary holds (defined, demangled), not one it calls.
if(DEFINED_SYMBOLS)
    execute_process(COMMAND "${NM}" -C "${ARCHIVE}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
else()
    execute_process(COMMAND "${NM}" -u "${ARCHIVE}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
endif()
if(NOT status EQUAL 0)
    message(FATAL_ERROR "calls_prax_check: ${NM} ${ARCHIVE} failed (${status}): ${err}")
endif()

set(missing)
foreach(symbol IN LISTS SYMBOLS)
    if(DEFINED_SYMBOLS)
        if(NOT out MATCHES "[ \t][TtWw] [^\n]*::${symbol}\\(")
            list(APPEND missing ${symbol})
        endif()
    # C symbols: plain on ELF and COFF, with a leading underscore on Mach-O.
    elseif(NOT out MATCHES "(^|[ \t\n])_?${symbol}(\n|$)")
        list(APPEND missing ${symbol})
    endif()
endforeach()
if(missing)
    if(DEFINED_SYMBOLS)
        message(FATAL_ERROR "calls_prax_check: ${ARCHIVE} does not hold ${missing}: the window child has no Prax painter")
    endif()
    message(FATAL_ERROR "calls_prax_check: the window layer no longer calls Prax's ${missing} (${ARCHIVE})")
endif()
message("calls_prax_check: the window layer calls ${SYMBOLS}")
