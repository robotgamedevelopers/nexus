# Runs one TLC check of a core model and judges its outcome. ctest runs it as `cmake -D... -P tlc.cmake`.
#
#   WORK      a directory of its own for this run (emptied first); TLC runs on a copy of the models there
#   MODELS    core/models (its *.tla and *.cfg, and witnesses/*, are copied)
#   MODULE    the module TLC checks
#   CFG       the configuration, relative to MODELS
#   EXPECT    pass | invariant | action | liveness | deadlock: pass needs TLC's "No error has been found"; invariant and
#             action need PROPERTY named as the invariant, or the property of a step, TLC found violated; liveness needs
#             a temporal property violated (its configuration checks that one alone); deadlock needs "Deadlock reached"
#   PROPERTY  with invariant or action: the one whose violation is expected
#   WALK      optional: a walk program, run first as `WALK SEED STEPS WORK/DATA.tla [--faulty-FAULTY]`; it writes the
#             trace module DATA (the module name, e.g. CoreLockTraceData) and must write at least STEPS records
#   DATA, SEED, STEPS, FAULTY   with WALK
#   NODEADLOCK  ON passes -deadlock (a spec whose bounded behaviours end), never with EXPECT deadlock
#
# The jar is $ENV{TLA2TOOLS_JAR}; java is $ENV{JAVA}, else java on PATH. Nothing is skipped: a missing jar, java or
# walk output fails the test by name.
cmake_minimum_required(VERSION 3.20)

foreach(v WORK MODELS MODULE CFG EXPECT)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: ${v} is not set")
    endif()
endforeach()
set(jar "$ENV{TLA2TOOLS_JAR}")
if(jar STREQUAL "" OR NOT EXISTS "${jar}")
    message(FATAL_ERROR "tlc.cmake: TLA2TOOLS_JAR ('${jar}') is not the path of tla2tools.jar")
endif()
if(NOT "$ENV{JAVA}" STREQUAL "")
    set(java "$ENV{JAVA}")
else()
    find_program(java java)
    if(NOT java)
        message(FATAL_ERROR "tlc.cmake: no java on PATH; set JAVA")
    endif()
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
file(GLOB specs "${MODELS}/*.tla" "${MODELS}/*.cfg" "${MODELS}/witnesses/*.cfg" "${MODELS}/witnesses/*.tla")
file(COPY ${specs} DESTINATION "${WORK}")
get_filename_component(cfg_name "${CFG}" NAME)

if(DEFINED WALK AND NOT WALK STREQUAL "")
    set(walk_args ${SEED} ${STEPS} "${WORK}/${DATA}.tla")
    if(DEFINED MODE AND NOT MODE STREQUAL "")
        list(APPEND walk_args ${MODE})
    endif()
    if(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        list(APPEND walk_args --faulty-${FAULTY})
    endif()
    file(MAKE_DIRECTORY "${WORK}/walk")
    execute_process(COMMAND "${WALK}" ${walk_args} WORKING_DIRECTORY "${WORK}/walk"
                    RESULT_VARIABLE walk_result OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out)
    message("${walk_out}")
    if(NOT walk_result EQUAL 0)
        message(FATAL_ERROR "tlc.cmake: the walk ${WALK} exited ${walk_result}")
    endif()
    if(NOT EXISTS "${WORK}/${DATA}.tla")
        message(FATAL_ERROR "tlc.cmake: the walk wrote no ${DATA}.tla")
    endif()
    if(NOT walk_out MATCHES "records ([0-9]+)")
        message(FATAL_ERROR "tlc.cmake: the walk did not say how many records it wrote")
    endif()
    if(CMAKE_MATCH_1 LESS STEPS)
        message(FATAL_ERROR "tlc.cmake: the walk wrote ${CMAKE_MATCH_1} records, fewer than its ${STEPS} steps")
    endif()
endif()

set(workers 2)
if(NOT "$ENV{NEXUS_TLC_CORES}" STREQUAL "")
    set(workers "$ENV{NEXUS_TLC_CORES}")
endif()
set(args -XX:+UseParallelGC -Djava.io.tmpdir=${WORK} -cp "${jar}" tlc2.TLC -workers ${workers} -cleanup
    -metadir "${WORK}/states" -config "${cfg_name}")
if(NODEADLOCK)
    list(APPEND args -deadlock)
endif()
list(APPEND args ${MODULE})
execute_process(COMMAND "${java}" ${args} WORKING_DIRECTORY "${WORK}"
                RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE out)
# TLC's states can be tens of gigabytes, and nothing reads them once it has ended, whatever it found.
file(REMOVE_RECURSE "${WORK}/states")
message("${out}")

if(EXPECT STREQUAL "pass")
    if(NOT out MATCHES "Model checking completed\\. No error has been found\\." OR NOT result EQUAL 0)
        message(FATAL_ERROR "tlc.cmake: ${MODULE} ${CFG}: expected no error; TLC exited ${result}")
    endif()
    # A spec with no initial state checks nothing, and TLC still says "No error": a trace whose first record is no
    # initial state of the spec would pass so (v1.0.80 tests/model/tlc.cmake, which met it).
    if(NOT out MATCHES "Finished computing initial states: [1-9][0-9,]* distinct state")
        message(FATAL_ERROR "tlc.cmake: ${MODULE} ${CFG}: TLC found no initial state, so it checked nothing")
    endif()
elseif(EXPECT STREQUAL "invariant")
    if(NOT out MATCHES "Invariant ${PROPERTY} is violated")
        message(FATAL_ERROR "tlc.cmake: ${MODULE} ${CFG}: expected invariant ${PROPERTY} violated; it was not")
    endif()
elseif(EXPECT STREQUAL "action")
    if(NOT out MATCHES "Action property ${PROPERTY} [^\n]*is violated")
        message(FATAL_ERROR "tlc.cmake: ${MODULE} ${CFG}: expected action property ${PROPERTY} violated; it was not")
    endif()
elseif(EXPECT STREQUAL "liveness")
    if(NOT out MATCHES "Temporal propert(ies were|y [^\n]* was) violated")
        message(FATAL_ERROR "tlc.cmake: ${MODULE} ${CFG}: expected a temporal property violated; none was")
    endif()
elseif(EXPECT STREQUAL "deadlock")
    if(NOT out MATCHES "Deadlock reached")
        message(FATAL_ERROR "tlc.cmake: ${MODULE} ${CFG}: expected a deadlock (a step the spec does not allow); none")
    endif()
elseif(EXPECT STREQUAL "action")
    if(NOT out MATCHES "Action property ${PROPERTY} [^\n]*is violated")
        message(FATAL_ERROR "tlc.cmake: ${MODULE} ${CFG}: expected action property ${PROPERTY} violated; it was not")
    endif()
elseif(EXPECT STREQUAL "liveness")
    if(NOT out MATCHES "Temporal propert(ies were|y [^\n]* was) violated")
        message(FATAL_ERROR "tlc.cmake: ${MODULE} ${CFG}: expected a temporal property violated; none was")
    endif()
else()
    message(FATAL_ERROR "tlc.cmake: EXPECT is ${EXPECT}, not pass, invariant, deadlock, action or liveness")
endif()
message("tlc.cmake: ${MODULE} ${CFG}: ${EXPECT}${PROPERTY} as expected")
