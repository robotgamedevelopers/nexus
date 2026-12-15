set(TLC "${CMAKE_CURRENT_SOURCE_DIR}/tlc.cmake")
set(MODELS "${CMAKE_CURRENT_SOURCE_DIR}")
set(WORK_BASE "${CMAKE_CURRENT_BINARY_DIR}/work")

if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_STARLARK_MODELS is ON but TLA2TOOLS_JAR is not set or does not exist")
endif()
find_program(NEXUS_TLC_JAVA java PATHS "$ENV{HOME}/sdk/bin" /home/glenn/sdk/bin /usr/bin)
if(NOT NEXUS_TLC_JAVA)
    message(FATAL_ERROR "NEXUS_STARLARK_MODELS is ON but java was not found")
endif()

function(add_a13_tlc_test name module cfg expect)
    cmake_parse_arguments(ARG "" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY;NODEADLOCK" "" ${ARGN})
    set(args
        -DWORK=${WORK_BASE}/${name}
        -DMODELS=${MODELS}
        -DMODULE=${module}
        -DCFG=${cfg}
        -DEXPECT=${expect}
        -DJAVA=${NEXUS_TLC_JAVA})
    if(ARG_PROPERTY)
        list(APPEND args -DPROPERTY=${ARG_PROPERTY})
    endif()
    if(ARG_NODEADLOCK)
        list(APPEND args -DNODEADLOCK=${ARG_NODEADLOCK})
    endif()
    if(ARG_WALK)
        list(APPEND args -DWALK=$<TARGET_FILE:${ARG_WALK}> -DDATA=${ARG_DATA} -DSEED=${ARG_SEED} -DSTEPS=${ARG_STEPS})
        if(ARG_FAULTY)
            list(APPEND args -DFAULTY=${ARG_FAULTY})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${args} -P "${TLC}")
    set_tests_properties(${name} PROPERTIES LABELS model)
    if(NOT NEXUS_TLC_UNCAPPED)
        set_tests_properties(${name} PROPERTIES TIMEOUT 120)
    endif()
endfunction()

add_a13_tlc_test(a13_model_app_starlark AppStarlark AppStarlark.cfg pass)
add_a13_tlc_test(a13_witness_activate_untested AppStarlark witnesses/WAppStarlarkActivateUntested.cfg invariant PROPERTY OnlyTestedLive)
add_a13_tlc_test(a13_witness_drop_last_good AppStarlark witnesses/WAppStarlarkDropLastGood.cfg invariant PROPERTY LastGoodPreserved)
add_a13_tlc_test(a13_witness_unbounded_loop AppStarlark witnesses/WAppStarlarkUnboundedLoop.cfg invariant PROPERTY EvalBounded)
add_a13_tlc_test(a13_witness_raw_secret AppStarlark witnesses/WAppStarlarkRawSecret.cfg invariant PROPERTY NoRawSecret)
add_a13_tlc_test(a13_witness_torn_bundle AppStarlark witnesses/WAppStarlarkTornBundle.cfg invariant PROPERTY BundleAtomic)

foreach(seed IN ITEMS 1 2 3)
    add_a13_tlc_test(a13_trace_seed_${seed} AppStarlarkTrace AppStarlarkTrace.cfg pass
        WALK nexus_a13_walk DATA AppStarlarkTraceData SEED ${seed} STEPS 35)
endforeach()

add_a13_tlc_test(a13_trace_faulty_activate_untested AppStarlarkTrace
    witnesses/WAppStarlarkTraceActivateUntested.cfg invariant
    PROPERTY OnlyTestedLive NODEADLOCK ON
    WALK nexus_a13_walk DATA AppStarlarkTraceData SEED 1 STEPS 12 FAULTY activateuntested)
add_a13_tlc_test(a13_trace_faulty_drop_last_good AppStarlarkTrace
    witnesses/WAppStarlarkTraceDropLastGood.cfg invariant
    PROPERTY LastGoodPreserved NODEADLOCK ON
    WALK nexus_a13_walk DATA AppStarlarkTraceData SEED 2 STEPS 12 FAULTY droplastgood)
add_a13_tlc_test(a13_trace_faulty_unbounded_loop AppStarlarkTrace
    witnesses/WAppStarlarkTraceUnboundedLoop.cfg invariant
    PROPERTY EvalBounded NODEADLOCK ON
    WALK nexus_a13_walk DATA AppStarlarkTraceData SEED 1 STEPS 12 FAULTY unboundedloop)
add_a13_tlc_test(a13_trace_faulty_raw_secret AppStarlarkTrace
    witnesses/WAppStarlarkTraceRawSecret.cfg invariant
    PROPERTY NoRawSecret NODEADLOCK ON
    WALK nexus_a13_walk DATA AppStarlarkTraceData SEED 2 STEPS 12 FAULTY rawsecret)
