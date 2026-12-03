# A walk on real files that is cut short leaves nothing in the build tree that cannot be deleted. The placement,
# handover, supervision, migration and takeover walks place builds sealed (mode 555), as the store does, and clean up
# when they finish; one killed at its time limit leaves them. A sealed tree left in WORK makes the next tlc.cmake run,
# and a CI runner's next checkout, fail to empty the directory. Invoked by ctest as `cmake -D... -P tlc_unsealed.cmake`:
#
#   WORK        a directory of its own for this test
#   MODELS      a models directory (only copied)
#   TLC         tests/store/tlc.cmake
#
# It runs tlc.cmake's walk step (STOP_AFTER_WALK) with sealing_walk.cmake, which seals a build and fails, twice on the
# same WORK. Each run must fail for the walk's own reason, and leave nothing in WORK its owner cannot write.

cmake_minimum_required(VERSION 3.28)

foreach(v WORK MODELS TLC)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "tlc_unsealed.cmake: ${v} is not set")
    endif()
endforeach()

set(walk "${CMAKE_CURRENT_LIST_DIR}/sealing_walk.cmake")
foreach(run 1 2)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -DWORK=${WORK} -DMODELS=${MODELS} -DMODULE=PlacementTrace -DCFG=PlacementTrace.cfg
                -DEXPECT=pass -DWALK=${CMAKE_COMMAND} -DWALK_ARGS=-P,${walk} -DWALK_OUT=PlacementTraceData.tla
                -DSTOP_AFTER_WALK=ON -P "${TLC}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out)
    if(rc EQUAL 0 OR NOT out MATCHES "sealing_walk: cut short")
        message(FATAL_ERROR "tlc_unsealed: run ${run} of tlc.cmake did not fail for the walk's reason (${rc}):\n${out}")
    endif()
    if(NOT EXISTS "${WORK}/walk-files/server/builds/0123/bin/nexus-server")
        message(FATAL_ERROR "tlc_unsealed: run ${run} left no placed build in ${WORK}:\n${out}")
    endif()
    execute_process(COMMAND find "${WORK}" ! -perm -u+w
        RESULT_VARIABLE rc OUTPUT_VARIABLE sealed ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "tlc_unsealed: find over ${WORK} failed (${rc}): ${err}")
    endif()
    if(NOT sealed STREQUAL "")
        message(FATAL_ERROR "tlc_unsealed: run ${run} left what its owner cannot write in ${WORK}:\n${sealed}")
    endif()
endforeach()
message("tlc_unsealed: two walks cut short, nothing sealed left in ${WORK}")
