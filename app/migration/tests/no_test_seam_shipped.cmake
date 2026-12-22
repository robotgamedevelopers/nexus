# The build check of roadmap row 5.5: the shipped migration library carries no test fault switch.
# -DSHIPPED=<the shipped library> -DSEAMED=<the test library built with NEXUS_MIGRATION_TEST_SEAM>
# handover.cpp defines the marker below only with the seam; the test library must hold it (so this check is shown
# to see it) and the shipped one must not.
set(marker "NEXUS-MIGRATION-TEST-SEAM-COMPILED-IN")
foreach(var SHIPPED SEAMED)
    if(NOT DEFINED ${var} OR NOT EXISTS "${${var}}")
        message(FATAL_ERROR "no_test_seam_shipped: ${var} ('${${var}}') is not a built library")
    endif()
endforeach()
file(STRINGS "${SEAMED}" seamed_hits REGEX "${marker}" LIMIT_COUNT 1)
if(NOT seamed_hits)
    message(FATAL_ERROR "no_test_seam_shipped: the seam marker is not in the test library ${SEAMED}: "
                        "this check cannot see the seam, so it proves nothing")
endif()
file(STRINGS "${SHIPPED}" shipped_hits REGEX "${marker}" LIMIT_COUNT 1)
if(shipped_hits)
    message(FATAL_ERROR "no_test_seam_shipped: the shipped library ${SHIPPED} carries the test fault seam")
endif()
message(STATUS "no_test_seam_shipped: ${SHIPPED} has no test fault seam; ${SEAMED} has it")
