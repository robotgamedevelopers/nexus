# Each test program that reaches the window server refuses, before any AppKit call, where NEXUS_TEST_DISPLAY is not 1
# (display_guard.h): it exits with the refusal's code and says why, and so shows no window, takes no keyboard focus and
# plays no sound on the machine it runs on. With its guard removed (the planted bug) it runs its checks instead: this
# test is red.
#
#   cmake "-DPROGRAMS=<program>[;<program> <args>...]..." -P display_refused.cmake
#
# PROGRAMS: one entry per program; an entry's words are separated by `|` (its arguments, if it needs any to start).

foreach(entry IN LISTS PROGRAMS)
    string(REPLACE "|" ";" command "${entry}")
    list(GET command 0 program)
    foreach(value "" "0" "yes")
        if(value STREQUAL "")
            set(env --unset=NEXUS_TEST_DISPLAY)
        else()
            set(env NEXUS_TEST_DISPLAY=${value})
        endif()
        execute_process(COMMAND ${CMAKE_COMMAND} -E env ${env} ${command}
            RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 10)
        if(NOT result EQUAL 3 OR NOT err MATCHES "refused: this test reaches the window server")
            message(FATAL_ERROR "${program} with NEXUS_TEST_DISPLAY='${value}' did not refuse (exit ${result}): it may "
                "reach the window server of the machine it runs on\nstdout: ${out}\nstderr: ${err}")
        endif()
        if(NOT out STREQUAL "")
            message(FATAL_ERROR "${program} printed before its refusal: ${out}")
        endif()
    endforeach()
    message(STATUS "${program}: refused without NEXUS_TEST_DISPLAY=1")
endforeach()
