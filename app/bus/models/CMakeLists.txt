if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_APP_BUS_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(bus_java java)
if(NOT bus_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_APP_BUS_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

function(app_bus_tlc name module cfg expect)
    cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    if(T_NODEADLOCK)
        list(APPEND defs -DNODEADLOCK=ON)
    endif()
    if(T_WALK)
        list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
        if(T_FAULTY)
            list(APPEND defs -DFAULTY=${T_FAULTY})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    if(NEXUS_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

app_bus_tlc(app_bus_tlc AppBus AppBus.cfg pass)
app_bus_tlc(app_bus_tlc_silentlylost AppBus witnesses/WAppBusSilentlyLost.cfg invariant PROPERTY NeverSilentlyLost)
app_bus_tlc(app_bus_tlc_doubletake AppBus witnesses/WAppBusDoubleTake.cfg invariant PROPERTY OneTaker)
app_bus_tlc(app_bus_tlc_midturnavailable AppBus witnesses/WAppBusMidTurnAvailable.cfg invariant PROPERTY AvailableNoMidTurn)
app_bus_tlc(app_bus_tlc_deliverwhileoff AppBus witnesses/WAppBusDeliverWhileOff.cfg invariant PROPERTY NoneWhileOff)
app_bus_tlc(app_bus_tlc_secretmessage AppBus witnesses/WAppBusSecretMessage.cfg invariant PROPERTY NoUnredactedSecret)
app_bus_tlc(app_bus_tlc_stackscheduled AppBus witnesses/WAppBusStackScheduled.cfg invariant PROPERTY NoStackedScheduled)
app_bus_tlc(app_bus_tlc_closerestores AppBus witnesses/WAppBusCloseRestores.cfg invariant PROPERTY ArchivedStaysArchived)
app_bus_tlc(app_bus_tlc_migratedrop AppBus witnesses/WAppBusMigrateDrop.cfg invariant PROPERTY NoMessageLostOnMigrate)

foreach(seed 1 2 3)
    app_bus_tlc(app_bus_tlc_trace_${seed} AppBusTrace AppBusTrace.cfg pass
                WALK app_bus_walk DATA AppBusTraceData SEED ${seed} STEPS 300)
endforeach()
app_bus_tlc(app_bus_tlc_trace_faulty AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY silentlylost)
app_bus_tlc(app_bus_tlc_trace_faulty_migratedrop AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY migratedrop)
app_bus_tlc(app_bus_tlc_trace_faulty_stackscheduled AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY stackscheduled)
app_bus_tlc(app_bus_tlc_trace_faulty_midturnavailable AppBusTrace witnesses/WAppBusTraceMidTurnAvailable.cfg
            invariant PROPERTY AvailableNoMidTurn
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY midturnavailable)
app_bus_tlc(app_bus_tlc_trace_faulty_deliverwhileoff AppBusTrace witnesses/WAppBusTraceDeliverWhileOff.cfg
            invariant PROPERTY NoneWhileOff
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY deliverwhileoff)
