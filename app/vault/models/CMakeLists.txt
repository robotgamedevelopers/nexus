if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_VAULT_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(vault_java java)
if(NOT vault_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_VAULT_MODELS is ON but java is not on PATH (or JAVA)")
endif()

function(vault_tlc name module cfg expect)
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

vault_tlc(vault_tlc_model AppVault AppVault.cfg pass)
vault_tlc(vault_tlc_classical_recipient AppVault witnesses/WAppVaultClassicalRecipient.cfg invariant PROPERTY PostQuantumOnly)
vault_tlc(vault_tlc_seat_leak AppVault witnesses/WAppVaultSeatLeak.cfg invariant PROPERTY SeatIsolation)
vault_tlc(vault_tlc_dropped_paste AppVault witnesses/WAppVaultDroppedPaste.cfg invariant PROPERTY ReceivedNeverDropped)
vault_tlc(vault_tlc_unredacted AppVault witnesses/WAppVaultUnredacted.cfg invariant PROPERTY OutputAlwaysRedacted)
vault_tlc(vault_tlc_nonadmin_exec AppVault witnesses/WAppVaultNonAdminExec.cfg invariant PROPERTY ExecAdminOnly)
vault_tlc(vault_tlc_unbacked_seat AppVault witnesses/WAppVaultUnbackedSeat.cfg invariant PROPERTY RegisteredSeatHasKey)

vault_tlc(vault_tlc_rekey AppVaultRekey AppVaultRekey.cfg pass)
vault_tlc(vault_tlc_rekey_abort_after_rename AppVaultRekey witnesses/WAppVaultRekeyAbortAfterRename.cfg invariant
          PROPERTY KeyNeverLost)
vault_tlc(vault_tlc_rekey_unlisted_sweep AppVaultRekey witnesses/WAppVaultRekeyUnlistedSweep.cfg invariant
          PROPERTY KeyNeverLost)
vault_tlc(vault_tlc_rekey_stale_recipient AppVaultRekey witnesses/WAppVaultRekeyStaleRecipient.cfg invariant
          PROPERTY KeyNeverLost)
vault_tlc(vault_tlc_rekey_global_sweep AppVaultRekey witnesses/WAppVaultRekeyGlobalSweep.cfg invariant
          PROPERTY KeyNeverLost)

foreach(seed 1 2 3)
    vault_tlc(vault_tlc_trace_${seed} AppVaultTrace AppVaultTrace.cfg pass
              WALK vault_walk DATA AppVaultTraceData SEED ${seed} STEPS 300)
endforeach()
vault_tlc(vault_tlc_trace_faulty_dropped AppVaultTrace AppVaultTrace.cfg invariant PROPERTY Matches
          WALK vault_walk DATA AppVaultTraceData SEED 1 STEPS 300 FAULTY droppedpaste)
vault_tlc(vault_tlc_trace_faulty_classical AppVaultTrace AppVaultTrace.cfg invariant PROPERTY Matches
          WALK vault_walk DATA AppVaultTraceData SEED 1 STEPS 300 FAULTY classicalrecipient)
