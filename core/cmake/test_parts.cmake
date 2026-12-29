# test_in_parts(<program> LABEL <label> TIMEOUT <seconds> PARTS <part>=<case>,<case>... [<part>=...])
#
# Registers a program whose cases have names (core/tests/cases.h) as one test for each part, <program>_<part>, each in a
# directory of its own, so that ctest runs them side by side. <program>_parts is the guard: it fails when a case is in no
# part, or in two, so that a case added to the program cannot be left out unseen.
function(test_in_parts program)
    cmake_parse_arguments(T "" "LABEL;TIMEOUT" "PARTS" ${ARGN})
    set(every "")
    foreach(part ${T_PARTS})
        string(REGEX MATCH "^([a-z_]+)=(.+)$" _ "${part}")
        set(name ${CMAKE_MATCH_1})
        string(REPLACE "," ";" cases "${CMAKE_MATCH_2}")
        list(APPEND every ${cases})
        set(dir ${CMAKE_CURRENT_BINARY_DIR}/run/${program}_${name})
        file(MAKE_DIRECTORY ${dir})
        add_test(NAME ${program}_${name} COMMAND ${program} ${cases} WORKING_DIRECTORY ${dir})
        set_tests_properties(${program}_${name} PROPERTIES LABELS ${T_LABEL} TIMEOUT ${T_TIMEOUT})
    endforeach()
    add_test(NAME ${program}_parts COMMAND ${program} --parts ${every})
    set_tests_properties(${program}_parts PROPERTIES LABELS ${T_LABEL} TIMEOUT 60)
endfunction()
