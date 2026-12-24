# The window layer calls Prax (roadmap row 4.3): every name in SYMBOLS is an undefined symbol of ARCHIVE's objects, which
# only Prax defines. Run by ctest as app_window_prax_calls_prax. NM is the toolchain's nm (CMAKE_NM).
cmake_minimum_required(VERSION 3.20)

foreach(var NM ARCHIVE SYMBOLS)
    if(NOT DEFINED ${var} OR "${${var}}" STREQUAL "")
        message(FATAL_ERROR "calls_prax_check: ${var} is not set")
    endif()
endforeach()

execute_process(COMMAND "${NM}" -u "${ARCHIVE}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "calls_prax_check: ${NM} -u ${ARCHIVE} failed (${status}): ${err}")
endif()

set(missing)
foreach(symbol IN LISTS SYMBOLS)
    # C symbols: plain on ELF and COFF, with a leading underscore on Mach-O.
    if(NOT out MATCHES "(^|[ \t\n])_?${symbol}(\n|$)")
        list(APPEND missing ${symbol})
    endif()
endforeach()
if(missing)
    message(FATAL_ERROR "calls_prax_check: the window layer no longer calls Prax's ${missing} (${ARCHIVE})")
endif()
message("calls_prax_check: the window layer calls ${SYMBOLS}")
