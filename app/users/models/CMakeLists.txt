# Engine A4 TLA+ model checks and trace validation against app/users/.
if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_USERS_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(users_java java)
if(NOT users_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_USERS_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

function(users_tlc name module cfg expect)
    cmake_parse_arguments(T "" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    if(T_WALK)
        list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
        if(T_FAULTY)
            list(APPEND defs -DFAULTY=${T_FAULTY})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
endfunction()

users_tlc(app_users_tlc AppUsers AppUsers.cfg pass)
users_tlc(app_users_tlc_nonadminasowner AppUsers witnesses/WAppUsersNonAdminAsOwner.cfg invariant PROPERTY NonAdminNeverRunsAsOwner)
users_tlc(app_users_tlc_setuidorder AppUsers witnesses/WAppUsersSetuidOrder.cfg invariant PROPERTY DropOrderAndGroups)
users_tlc(app_users_tlc_regainroot AppUsers witnesses/WAppUsersRegainRoot.cfg invariant PROPERTY DropIrreversible)
users_tlc(app_users_tlc_privuid AppUsers witnesses/WAppUsersPrivUid.cfg invariant PROPERTY UnprivilegedUidOnly)
users_tlc(app_users_tlc_sharedhomeread AppUsers witnesses/WAppUsersSharedHomeRead.cfg invariant PROPERTY HomesPrivate0700)
users_tlc(app_users_tlc_sudoergroup AppUsers witnesses/WAppUsersSudoerGroup.cfg invariant PROPERTY NoSudoerGroup)

foreach(seed 1 2 3)
    users_tlc(app_users_tlc_trace_${seed} AppUsersTrace AppUsersTrace.cfg pass
              WALK users_walk DATA AppUsersTraceData SEED ${seed} STEPS 250)
endforeach()
users_tlc(app_users_tlc_trace_faulty AppUsersTrace AppUsersTrace.cfg invariant PROPERTY Matches
          WALK users_walk DATA AppUsersTraceData SEED 1 STEPS 250 FAULTY nonadminasowner)
users_tlc(app_users_tlc_trace_sharedhomeread AppUsersTrace AppUsersTrace.cfg invariant PROPERTY Matches
          WALK users_walk DATA AppUsersTraceData SEED 1 STEPS 250 FAULTY sharedhomeread)
