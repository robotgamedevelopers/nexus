# Core's TLA+ checks (label model): each model at its instance, each reversed witness (TLC must find the violation
# named), and the code's trace checks (a walk of the real code, checked as a behaviour of the spec), with reversed
# trace witnesses (a faulty walk TLC must reject). cmake/tlc.cmake runs and judges each.
if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_CORE_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(core_java java)
if(NOT core_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_CORE_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

function(core_tlc name module cfg expect)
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

# The lock (CoreLock.tla).
core_tlc(core_tlc_lock CoreLock CoreLock.cfg pass)
core_tlc(core_tlc_lock_unlink CoreLock witnesses/WLockUnlink.cfg invariant PROPERTY Mutex)
core_tlc(core_tlc_lock_inherit CoreLock witnesses/WLockInherit.cfg invariant PROPERTY NoWedge)
core_tlc(core_tlc_lock_dirlock CoreLock witnesses/WLockDirlock.cfg invariant PROPERTY NoWedge)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_lock_trace_${seed} CoreLockTrace CoreLockTrace.cfg pass
             WALK core_lock_walk DATA CoreLockTraceData SEED ${seed} STEPS 400)
endforeach()
core_tlc(core_tlc_lock_trace_faulty CoreLockTrace CoreLockTrace.cfg invariant PROPERTY Matches
         WALK core_lock_walk DATA CoreLockTraceData SEED 1 STEPS 400 FAULTY noflock)

# The Windows handle handoff (CoreHandoff.tla, layer 1: platform/handoff.h, win32.cpp send_handle and recv_handle).
core_tlc(core_tlc_handoff CoreHandoff CoreHandoff.cfg pass NODEADLOCK)
core_tlc(core_tlc_handoff_closesource CoreHandoff witnesses/WHandoffCloseSource.cfg invariant PROPERTY OwnerCloses NODEADLOCK)
core_tlc(core_tlc_handoff_nononce CoreHandoff witnesses/WHandoffNoNonce.cfg invariant PROPERTY NoStaleAck NODEADLOCK)
core_tlc(core_tlc_handoff_noclaim CoreHandoff witnesses/WHandoffNoClaim.cfg invariant PROPERTY TakesItsOwn NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_handoff_trace_${seed} CoreHandoffTrace CoreHandoffTrace.cfg pass
             WALK core_handoff_walk DATA CoreHandoffTraceData SEED ${seed} STEPS 300)
endforeach()
core_tlc(core_tlc_handoff_trace_closesource CoreHandoffTrace CoreHandoffTrace.cfg invariant PROPERTY Matches
         WALK core_handoff_walk DATA CoreHandoffTraceData SEED 1 STEPS 300 FAULTY closesource)
core_tlc(core_tlc_handoff_trace_nononce CoreHandoffTrace CoreHandoffTrace.cfg deadlock
         WALK core_handoff_walk DATA CoreHandoffTraceData SEED 1 STEPS 300 FAULTY nononce)

# The durable replace (CoreDurable.tla).
core_tlc(core_tlc_durable CoreDurable CoreDurable.cfg pass NODEADLOCK)
core_tlc(core_tlc_durable_nosync CoreDurable witnesses/WDurableNosync.cfg invariant PROPERTY WholeOnDisk NODEADLOCK)
core_tlc(core_tlc_durable_inplace CoreDurable witnesses/WDurableInplace.cfg invariant PROPERTY WholeInMemory NODEADLOCK)
core_tlc(core_tlc_durable_nodirsync CoreDurable witnesses/WDurableNodirsync.cfg invariant PROPERTY DurableOnDisk
         NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_durable_trace_${seed} CoreDurableTrace CoreDurableTrace.cfg pass
             WALK core_durable_walk DATA CoreDurableTraceData SEED ${seed} STEPS 400)
endforeach()
core_tlc(core_tlc_durable_trace_faulty CoreDurableTrace CoreDurableTrace.cfg invariant PROPERTY Matches
         WALK core_durable_walk DATA CoreDurableTraceData SEED 1 STEPS 400 FAULTY inplace)

# Process reap (CoreReap.tla).
core_tlc(core_tlc_reap CoreReap CoreReap.cfg pass NODEADLOCK)
core_tlc(core_tlc_reap_killreaped CoreReap witnesses/WReapKillreaped.cfg invariant PROPERTY NoStrangerKilled NODEADLOCK)
core_tlc(core_tlc_reap_nowait CoreReap witnesses/WReapNowait.cfg invariant PROPERTY NoZombie NODEADLOCK)
core_tlc(core_tlc_reap_grouponly CoreReap witnesses/WReapGrouponly.cfg invariant PROPERTY NoHang NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_reap_trace_${seed} CoreReapTrace CoreReapTrace.cfg pass
             WALK core_reap_walk DATA CoreReapTraceData SEED ${seed} STEPS 300)
endforeach()
core_tlc(core_tlc_reap_trace_faulty CoreReapTrace CoreReapTrace.cfg deadlock
         WALK core_reap_walk DATA CoreReapTraceData SEED 1 STEPS 300 FAULTY killreaped)

# Boot and fallback core (CoreBoot.tla, layer 2). The faulty walk runs until its planted fault and stops there (what a
# launcher does after promoting a build too early is not the code's), so it asks for one step.
core_tlc(core_tlc_boot CoreBoot CoreBoot.cfg pass)
core_tlc(core_tlc_boot_noplacesync CoreBoot witnesses/WBootNoplacesync.cfg invariant PROPERTY LinksValid)
core_tlc(core_tlc_boot_earlypromote CoreBoot witnesses/WBootEarlypromote.cfg invariant PROPERTY FallbackGood)
core_tlc(core_tlc_boot_killnoreap CoreBoot witnesses/WBootKillnoreap.cfg invariant PROPERTY GoodNotRefused)
core_tlc(core_tlc_boot_notried CoreBoot witnesses/WBootNotried.cfg temporal PROPERTY Settles)
core_tlc(core_tlc_boot_nodeadline CoreBoot witnesses/WBootNodeadline.cfg temporal PROPERTY Settles)
core_tlc(core_tlc_boot_cutrefuse CoreBoot witnesses/WBootCutrefuse.cfg invariant PROPERTY SoundNeverRefused)
core_tlc(core_tlc_boot_exitonapp CoreBoot witnesses/WBootExitonapp.cfg invariant PROPERTY SoundNeverRefused)
core_tlc(core_tlc_boot_termnoreap CoreBoot witnesses/WBootTermnoreap.cfg invariant PROPERTY CleanStop)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_boot_trace_${seed} CoreBootTrace CoreBootTrace.cfg pass
             WALK core_boot_walk DATA CoreBootTraceData SEED ${seed} STEPS 300)
endforeach()
core_tlc(core_tlc_boot_trace_faulty CoreBootTrace CoreBootTrace.cfg invariant PROPERTY Matches
         WALK core_boot_walk DATA CoreBootTraceData SEED 1 STEPS 1 FAULTY earlypromote)

# Core record (CoreRecord.tla, layer 3).
core_tlc(core_tlc_record CoreRecord CoreRecord.cfg pass NODEADLOCK)
core_tlc(core_tlc_record_nolock CoreRecord witnesses/WRecordNolock.cfg invariant PROPERTY NoLostUpdate NODEADLOCK)
core_tlc(core_tlc_record_nodurable CoreRecord witnesses/WRecordNodurable.cfg invariant PROPERTY AtomicDurable NODEADLOCK)
core_tlc(core_tlc_record_clobbercorrupt CoreRecord witnesses/WRecordClobbercorrupt.cfg invariant PROPERTY NoClobberUnreadable NODEADLOCK)
core_tlc(core_tlc_record_shunlastgood CoreRecord witnesses/WRecordShunlastgood.cfg invariant PROPERTY LastGoodNotShunned NODEADLOCK)
core_tlc(core_tlc_record_dropheld CoreRecord witnesses/WRecordDropheld.cfg invariant PROPERTY HeldPreserved NODEADLOCK)
core_tlc(core_tlc_record_badcompat CoreRecord witnesses/WRecordBadcompat.cfg invariant PROPERTY AdditiveReadable NODEADLOCK)
core_tlc(core_tlc_record_badring CoreRecord witnesses/WRecordBadring.cfg invariant PROPERTY RingConsistent NODEADLOCK)
core_tlc(core_tlc_record_noballast CoreRecord witnesses/WRecordNoballast.cfg invariant PROPERTY EnospcRollbackSafe NODEADLOCK)
core_tlc(core_tlc_record_tornfirstbrick CoreRecord witnesses/WRecordTornfirstbrick.cfg invariant PROPERTY FirstTearReadable NODEADLOCK)
core_tlc(core_tlc_record_regrowfull CoreRecord witnesses/WRecordRegrowfull.cfg invariant PROPERTY StartSurvivesFullDisk NODEADLOCK)
core_tlc(core_tlc_record_resetfull CoreRecord witnesses/WRecordResetfull.cfg invariant PROPERTY ResetRecoversFullDisk NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_record_trace_${seed} CoreRecordTrace CoreRecordTrace.cfg pass
             WALK core_record_walk DATA CoreRecordTraceData SEED ${seed} STEPS 300)
endforeach()
core_tlc(core_tlc_record_trace_faulty CoreRecordTrace CoreRecordTrace.cfg invariant PROPERTY Matches NODEADLOCK
         WALK core_record_walk DATA CoreRecordTraceData SEED 1 STEPS 1 FAULTY dropheld)

# The connection (CoreConnection.tla, layer 4).
core_tlc(core_tlc_connection CoreConnection CoreConnection.cfg pass)
core_tlc(core_tlc_connection_auth CoreConnection witnesses/WConnectionAuth.cfg invariant PROPERTY AuthBeforeRoam)
core_tlc(core_tlc_connection_replay CoreConnection witnesses/WConnectionReplay.cfg invariant PROPERTY NoReplayAccepted)
core_tlc(core_tlc_connection_drop_outage CoreConnection witnesses/WConnectionDropOutage.cfg invariant PROPERTY SessionPreserved)
core_tlc(core_tlc_connection_no_roam CoreConnection witnesses/WConnectionNoRoam.cfg temporal PROPERTY ResumesAfterOutageAndRoam)
core_tlc(core_tlc_connection_unordered CoreConnection witnesses/WConnectionUnordered.cfg invariant PROPERTY OrderedDelivery)
core_tlc(core_tlc_connection_nonce_reuse CoreConnection witnesses/WConnectionNonceReuse.cfg invariant PROPERTY MonotonicNonce)
core_tlc(core_tlc_connection_weak_key CoreConnection witnesses/WConnectionWeakKey.cfg invariant PROPERTY PostQuantumKey)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_connection_trace_${seed} CoreConnectionTrace CoreConnectionTrace.cfg pass
             WALK core_link_walk DATA CoreConnectionTraceData SEED ${seed} STEPS 120)
endforeach()
core_tlc(core_tlc_connection_trace_faulty CoreConnectionTrace CoreConnectionTrace.cfg invariant PROPERTY Matches NODEADLOCK
         WALK core_link_walk DATA CoreConnectionTraceData SEED 1 STEPS 1 FAULTY noauth)
# The mutation: the same walk on link code whose replay check accepts everything (NEXUS_CORE_FAULT_ACCEPT_REPLAY).
core_tlc(core_tlc_connection_trace_mut_replay CoreConnectionTrace CoreConnectionTrace.cfg invariant PROPERTY NoReplayAccepted
         NODEADLOCK WALK core_link_walk_mut_replay DATA CoreConnectionTraceData SEED 1 STEPS 120)
# The link across restarts (CoreLinkEpoch.tla, layer 4: the sequence layout at 2 counter bits, epochs, the floor,
# the nudge, the connection held across an application swap), its reversed witnesses, and the code's trace checks with
# a planted-fault mutant for each invariant the trace carries (core/tests/link_epoch_walk.cpp).
core_tlc(core_tlc_link_epoch CoreLinkEpoch CoreLinkEpoch.cfg pass NODEADLOCK)
core_tlc(core_tlc_link_epoch_live CoreLinkEpoch CoreLinkEpochLive.cfg pass NODEADLOCK)
core_tlc(core_tlc_link_epoch_noepoch CoreLinkEpoch witnesses/WLinkEpochNoEpoch.cfg invariant PROPERTY NoNonceReuse NODEADLOCK)
core_tlc(core_tlc_link_epoch_wrap CoreLinkEpoch witnesses/WLinkEpochWrap.cfg invariant PROPERTY NoNonceReuse NODEADLOCK)
core_tlc(core_tlc_link_epoch_oldorder CoreLinkEpoch witnesses/WLinkEpochOldOrder.cfg invariant PROPERTY RestartNeverSilenced NODEADLOCK)
core_tlc(core_tlc_link_epoch_nofloor CoreLinkEpoch witnesses/WLinkEpochNoFloor.cfg invariant PROPERTY NoReplayAcrossRestart NODEADLOCK)
core_tlc(core_tlc_link_epoch_nonudge CoreLinkEpoch witnesses/WLinkEpochNoNudge.cfg temporal PROPERTY ReconnectAfterRestart NODEADLOCK)
core_tlc(core_tlc_link_epoch_appowned CoreLinkEpoch witnesses/WLinkEpochAppOwned.cfg invariant PROPERTY ConnectionSurvivesSwap NODEADLOCK)
# The store's open (FileEpochStore::open, the client's link-client.adopted): deleted, foreign and stale files.
core_tlc(core_tlc_link_epoch_store CoreLinkEpoch CoreLinkEpochStore.cfg pass NODEADLOCK)
core_tlc(core_tlc_link_epoch_oldopen CoreLinkEpoch witnesses/WLinkEpochOldOpen.cfg invariant PROPERTY NoNonceTwice NODEADLOCK)
core_tlc(core_tlc_link_epoch_noadopted CoreLinkEpoch witnesses/WLinkEpochNoAdopted.cfg invariant PROPERTY NoNonceTwice NODEADLOCK)
# The code's residual, held red on purpose: an older copy of a side's own file opens (nothing on disk can tell), so
# a nonce is sent twice (Stale) and the peer floor goes back, so an old packet is taken in again (StaleFloor).
core_tlc(core_tlc_link_epoch_stale CoreLinkEpoch witnesses/WLinkEpochStale.cfg invariant PROPERTY NoNonceTwice NODEADLOCK)
core_tlc(core_tlc_link_epoch_stalefloor CoreLinkEpoch witnesses/WLinkEpochStaleFloor.cfg invariant PROPERTY NoReplayAcrossRestart
         NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_link_epoch_trace_${seed} CoreLinkEpochTrace CoreLinkEpochTrace.cfg pass NODEADLOCK
             WALK core_link_epoch_walk DATA CoreLinkEpochTraceData SEED ${seed} STEPS 200)
endforeach()
core_tlc(core_tlc_link_epoch_trace_mut_noepoch CoreLinkEpochTrace witnesses/WLinkEpochTraceNoNonceReuse.cfg invariant
         PROPERTY NoNonceReuse NODEADLOCK WALK core_link_epoch_walk_mut_noepoch DATA CoreLinkEpochTraceData SEED 1 STEPS 200)
core_tlc(core_tlc_link_epoch_trace_mut_nofloor CoreLinkEpochTrace witnesses/WLinkEpochTraceNoReplayAcrossRestart.cfg invariant
         PROPERTY NoReplayAcrossRestart NODEADLOCK WALK core_link_epoch_walk_mut_nofloor DATA CoreLinkEpochTraceData SEED 1 STEPS 200)
core_tlc(core_tlc_link_epoch_trace_mut_nonudge CoreLinkEpochTrace witnesses/WLinkEpochTraceReconnectAfterRestart.cfg invariant
         PROPERTY ReconnectAfterRestart NODEADLOCK WALK core_link_epoch_walk_mut_nonudge DATA CoreLinkEpochTraceData SEED 1 STEPS 200
         FAULTY wide)
core_tlc(core_tlc_link_epoch_trace_mut_oldopen CoreLinkEpochTrace witnesses/WLinkEpochTraceNoNonceTwice.cfg invariant
         PROPERTY NoNonceTwice NODEADLOCK WALK core_link_epoch_walk_mut_oldopen DATA CoreLinkEpochTraceData SEED 1 STEPS 200)
# Held processes (CoreHeld.tla, layer 5).
core_tlc(core_tlc_held CoreHeld CoreHeld.cfg pass NODEADLOCK)
core_tlc(core_tlc_held_killonswap CoreHeld witnesses/WHeldKillOnSwap.cfg invariant PROPERTY HeldSurviveSwap NODEADLOCK)
core_tlc(core_tlc_held_leakhandle CoreHeld witnesses/WHeldLeakHandle.cfg invariant PROPERTY NoLeakedHandles NODEADLOCK)
core_tlc(core_tlc_held_partiallend CoreHeld witnesses/WHeldPartialLend.cfg invariant PROPERTY NoLeakedHandles NODEADLOCK)
core_tlc(core_tlc_held_killreaped CoreHeld witnesses/WHeldKillReaped.cfg invariant PROPERTY NoStrangerKilled NODEADLOCK)
core_tlc(core_tlc_held_stalepid CoreHeld witnesses/WHeldStalePid.cfg invariant PROPERTY NoStaleAdopt NODEADLOCK)
core_tlc(core_tlc_held_lenddead CoreHeld witnesses/WHeldLendDead.cfg invariant PROPERTY DeadLentHasStatus NODEADLOCK)
core_tlc(core_tlc_held_allowheldinstall CoreHeld witnesses/WHeldAllowHeldInstall.cfg invariant PROPERTY InstallNeverFromHeld NODEADLOCK)
core_tlc(core_tlc_held_doubleexit CoreHeld witnesses/WHeldDoubleExit.cfg invariant PROPERTY AtMostOneExitPerEpoch NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_held_trace_${seed} CoreHeldTrace CoreHeldTrace.cfg pass
             WALK core_held_walk DATA CoreHeldTraceData SEED ${seed} STEPS 300)
endforeach()
core_tlc(core_tlc_held_trace_faulty CoreHeldTrace CoreHeldTrace.cfg deadlock
         WALK core_held_walk DATA CoreHeldTraceData SEED 1 STEPS 1 FAULTY killreaped)

# Core/application interface (CoreInterface.tla, layer 6).
core_tlc(core_tlc_interface CoreInterface CoreInterface.cfg pass)
core_tlc(core_tlc_interface_badmajor CoreInterface witnesses/WInterfaceBadMajor.cfg invariant PROPERTY VersionSafe)
core_tlc(core_tlc_interface_badminor CoreInterface witnesses/WInterfaceNewerMinor.cfg invariant PROPERTY VersionSafe)
core_tlc(core_tlc_interface_prehello CoreInterface witnesses/WInterfacePreHello.cfg invariant PROPERTY HandshakeFirst)
core_tlc(core_tlc_interface_duphello CoreInterface witnesses/WInterfaceDupHello.cfg invariant PROPERTY HandshakeFirst)
core_tlc(core_tlc_interface_rescueleak CoreInterface witnesses/WInterfaceRescueLeak.cfg invariant PROPERTY RescueNeverDelivered)
core_tlc(core_tlc_interface_badframe CoreInterface witnesses/WInterfaceBadFrame.cfg invariant PROPERTY FramesBounded)
core_tlc(core_tlc_interface_badhandle CoreInterface witnesses/WInterfaceBadHandle.cfg invariant PROPERTY FramesBounded)
core_tlc(core_tlc_interface_oldpeer CoreInterface witnesses/WInterfaceNewToOld.cfg invariant PROPERTY NewOnlyToNew)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_interface_trace_${seed} CoreInterfaceTrace CoreInterfaceTrace.cfg pass
             WALK core_interface_walk DATA CoreInterfaceTraceData SEED ${seed} STEPS 300)
endforeach()
core_tlc(core_tlc_interface_trace_faulty CoreInterfaceTrace CoreInterfaceTrace.cfg invariant PROPERTY Matches
         WALK core_interface_walk DATA CoreInterfaceTraceData SEED 1 STEPS 10 FAULTY rescueleak)

# Application supervisor (CoreSupervisor.tla, layer 7).
core_tlc(core_tlc_supervisor CoreSupervisor CoreSupervisor.cfg pass)
core_tlc(core_tlc_supervisor_earlygood CoreSupervisor witnesses/WSupervisorEarlygood.cfg invariant PROPERTY LastGoodPromoted)
core_tlc(core_tlc_supervisor_noswitchframe CoreSupervisor witnesses/WSupervisorNoswitchframe.cfg invariant PROPERTY SurfaceBeforePresent)
core_tlc(core_tlc_supervisor_noshun CoreSupervisor witnesses/WSupervisorNoshun.cfg invariant PROPERTY FailedBuildsShunned)
core_tlc(core_tlc_supervisor_badversion CoreSupervisor witnesses/WSupervisorBadversion.cfg invariant PROPERTY ActiveVersionCompat)
core_tlc(core_tlc_supervisor_noheartbeatrollback CoreSupervisor witnesses/WSupervisorNoheartbeatrollback.cfg temporal PROPERTY ProbationSettles)
core_tlc(core_tlc_supervisor_norescue CoreSupervisor witnesses/WSupervisorNorescue.cfg invariant PROPERTY RescueBounds)
core_tlc(core_tlc_supervisor_noplacesync CoreSupervisor witnesses/WSupervisorNoplacesync.cfg invariant PROPERTY PlacedValid)
core_tlc(core_tlc_supervisor_killnoreap CoreSupervisor witnesses/WSupervisorKillnoreap.cfg invariant PROPERTY ShunnedNotAlive)
core_tlc(core_tlc_supervisor_skipring CoreSupervisor witnesses/WSupervisorSkipring.cfg invariant PROPERTY RingStepBackBeforeRescue)
core_tlc(core_tlc_supervisor_nosigverify CoreSupervisor witnesses/WSupervisorNosigverify.cfg invariant PROPERTY PlacedAlwaysSigned)
core_tlc(core_tlc_supervisor_keyreplace CoreSupervisor CoreSupervisorKeyReplace.cfg pass)
core_tlc(core_tlc_supervisor_noreplacesign CoreSupervisor witnesses/WSupervisorNoreplacesign.cfg invariant PROPERTY RePlaceUpdatesSignature)
core_tlc(core_tlc_supervisor_enospcfail CoreSupervisor witnesses/WSupervisorEnospcfail.cfg invariant PROPERTY EmergencyRollbackSucceeds)
core_tlc(core_tlc_supervisor_clobberunreadable CoreSupervisor witnesses/WSupervisorClobberUnreadable.cfg invariant PROPERTY NoClobberUnreadable)
core_tlc(core_tlc_supervisor_deadwarmrollback CoreSupervisor witnesses/WSupervisorDeadWarmRollback.cfg invariant PROPERTY ActiveLgAlive)
core_tlc(core_tlc_supervisor_exitonrescue CoreSupervisor witnesses/WSupervisorExitonrescue.cfg invariant PROPERTY CoreUp)
core_tlc(core_tlc_supervisor_healthy CoreSupervisor CoreSupervisorHealthy.cfg pass)
core_tlc(core_tlc_supervisor_nohbsend CoreSupervisor witnesses/WSupervisorNohbsend.cfg invariant PROPERTY HealthyNeverShunned)
core_tlc(core_tlc_supervisor_noshell CoreSupervisor witnesses/WSupervisorNoshell.cfg temporal PROPERTY ShellBehindRescue)
core_tlc(core_tlc_supervisor_activatedirect CoreSupervisor witnesses/WSupervisorActivatedirect.cfg invariant PROPERTY LastGoodPromoted)
core_tlc(core_tlc_supervisor_shuninterrupted CoreSupervisor witnesses/WSupervisorShuninterrupted.cfg invariant PROPERTY HealthyNeverShunned)
# The slow open itself, and the window that waits beside it (CoreOpening.tla).
core_tlc(core_tlc_opening CoreOpening CoreOpening.cfg pass)
core_tlc(core_tlc_opening_unread CoreOpening witnesses/WOpeningUnread.cfg invariant PROPERTY NeverJudged)
core_tlc(core_tlc_opening_fixedtime CoreOpening witnesses/WOpeningFixedtime.cfg invariant PROPERTY NeverJudged)
core_tlc(core_tlc_opening_refusedisfailed CoreOpening witnesses/WOpeningRefusedisfailed.cfg invariant PROPERTY NeverJudged)
core_tlc(core_tlc_supervisor_refusals CoreSupervisor CoreSupervisorRefusals.cfg pass)
core_tlc(core_tlc_supervisor_slowopen CoreSupervisor witnesses/WSupervisorSlowopen.cfg invariant PROPERTY HealthyNeverShunned)
core_tlc(core_tlc_supervisor_shunrefused CoreSupervisor witnesses/WSupervisorShunrefused.cfg invariant PROPERTY HealthyNeverShunned)
core_tlc(core_tlc_supervisor_exitonsavefail CoreSupervisor witnesses/WSupervisorExitonsavefail.cfg invariant PROPERTY CoreUp)
core_tlc(core_tlc_supervisor_locknoretry CoreSupervisor witnesses/WSupervisorLocknoretry.cfg invariant PROPERTY CoreUp)
core_tlc(core_tlc_supervisor_markdrop CoreSupervisor witnesses/WSupervisorMarkdrop.cfg invariant PROPERTY MarkedMeansWritten)
core_tlc(core_tlc_supervisor_devnullstop CoreSupervisor witnesses/WSupervisorDevnullstop.cfg invariant PROPERTY CoreUp)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_supervisor_trace_${seed} CoreSupervisorTrace CoreSupervisorTrace.cfg pass
             WALK core_supervisor_walk DATA CoreSupervisorTraceData SEED ${seed} STEPS 250)
endforeach()
core_tlc(core_tlc_supervisor_trace_faulty CoreSupervisorTrace CoreSupervisorTrace.cfg invariant PROPERTY Matches
         WALK core_supervisor_walk DATA CoreSupervisorTraceData SEED 1 STEPS 1 FAULTY earlygood)

# Composed cross-layer system (CoreSystem.tla, Pillar 2: Boot + Record + Link + Held + Interface + Supervisor).
core_tlc(core_tlc_system CoreSystem CoreSystem.cfg pass)
core_tlc(core_tlc_system_shun_last_good CoreSystem witnesses/WSystemShunLastGood.cfg invariant PROPERTY LastGoodNotShunned)
core_tlc(core_tlc_system_stale_rollback_lg CoreSystem witnesses/WSystemStaleRollbackLg.cfg invariant PROPERTY PresentedSurfaceValid)
core_tlc(core_tlc_system_redial_link CoreSystem witnesses/WSystemRedialLinkOnSwap.cfg invariant PROPERTY LinkPreservedAcrossSwaps)
core_tlc(core_tlc_system_kill_held CoreSystem witnesses/WSystemKillHeldOnSwap.cfg invariant PROPERTY HeldPreservedAcrossSwaps)
core_tlc(core_tlc_system_stale_pid CoreSystem witnesses/WSystemStalePidOnRestart.cfg invariant PROPERTY NoStaleHeldAdopt)
core_tlc(core_tlc_system_clobber_corrupt CoreSystem witnesses/WSystemClobberCorrupt.cfg invariant PROPERTY NoClobberUnreadableRecord)
core_tlc(core_tlc_system_rescue_leak CoreSystem witnesses/WSystemRescueLeak.cfg invariant PROPERTY RescueChordNeverLeaked)
core_tlc(core_tlc_system_nodurable CoreSystem witnesses/WSystemNodurableRecord.cfg invariant PROPERTY AtomicRecordOnDisk)
core_tlc(core_tlc_system_noplacesync CoreSystem witnesses/WSystemNoPlaceSync.cfg invariant PROPERTY BootLinksValid)
core_tlc(core_tlc_system_early_promote CoreSystem witnesses/WSystemEarlyPromoteBoundary.cfg invariant PROPERTY LastGoodNotShunned)

# Window presenter (WindowPresenter.tla, layer 8).
core_tlc(core_tlc_window WindowPresenter WindowPresenter.cfg pass NODEADLOCK)
core_tlc(core_tlc_window_blankswap WindowPresenter witnesses/WWindowBlankFrameOnSwap.cfg invariant PROPERTY NoBlankOnSwap NODEADLOCK)
core_tlc(core_tlc_window_rescueleak WindowPresenter witnesses/WWindowRescueChordLeaked.cfg invariant PROPERTY RescueNeverLeaked NODEADLOCK)
core_tlc(core_tlc_window_crashdrop WindowPresenter witnesses/WWindowCrashDropsSurface.cfg invariant PROPERTY SurfacePreservedOnCrash NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_window_trace_${seed} WindowPresenterTrace WindowPresenterTrace.cfg pass NODEADLOCK
             WALK core_window_walk DATA WindowPresenterTraceData SEED ${seed} STEPS 250)
endforeach()
core_tlc(core_tlc_window_trace_faulty WindowPresenterTrace WindowPresenterTrace.cfg invariant PROPERTY Matches NODEADLOCK
         WALK core_window_walk DATA WindowPresenterTraceData SEED 1 STEPS 10 FAULTY blankswap)

# When the window is asked for a frame (FramePacer.tla, layer 8: window/frame_pacer.h).
core_tlc(core_tlc_pacer FramePacer FramePacer.cfg pass)
core_tlc(core_tlc_pacer_twoinflight FramePacer witnesses/WPacerTwoInFlight.cfg invariant PROPERTY OneInFlight)
core_tlc(core_tlc_pacer_lostdue FramePacer witnesses/WPacerLostDue.cfg invariant PROPERTY TickKept)
core_tlc(core_tlc_pacer_freerun FramePacer witnesses/WPacerFreeRun.cfg invariant PROPERTY NoMoreThanTicks)
core_tlc(core_tlc_pacer_stale FramePacer witnesses/WPacerStale.cfg invariant PROPERTY AnswersInFlight)
core_tlc(core_tlc_pacer_blank FramePacer witnesses/WPacerBlank.cfg invariant PROPERTY NeverBlank)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_pacer_trace_${seed} FramePacerTrace FramePacerTrace.cfg pass
             WALK core_frame_pacer_walk DATA FramePacerTraceData SEED ${seed} STEPS 300)
endforeach()
core_tlc(core_tlc_pacer_trace_faulty FramePacerTrace FramePacerTrace.cfg invariant PROPERTY Matches
         WALK core_frame_pacer_walk DATA FramePacerTraceData SEED 1 STEPS 10 FAULTY drop)

# The overlay (CoreOverlay.tla: window/overlay_rules.h and window/overlay.h; CoreToggleMotion.tla:
# window/toggle_motion.h). One walk of the real Overlay writes both traces.
core_tlc(core_tlc_overlay CoreOverlay CoreOverlay.cfg pass)
core_tlc(core_tlc_overlay_no_hotkey CoreOverlay CoreOverlayNoHotkey.cfg pass)
core_tlc(core_tlc_overlay_hidden_for_good WCoreOverlayHiddenForGood witnesses/WCoreOverlayHiddenForGood.cfg action PROPERTY RefusedShowStays NODEADLOCK)
core_tlc(core_tlc_toggle_motion CoreToggleMotion CoreToggleMotion.cfg pass)
core_tlc(core_tlc_overlay_escape_ignored WCoreOverlayEscapeIgnored witnesses/WCoreOverlayEscapeIgnored.cfg action PROPERTY EscapeHides NODEADLOCK)
core_tlc(core_tlc_overlay_escape_keeps_keyed WCoreOverlayEscapeKeepsKeyed witnesses/WCoreOverlayEscapeKeepsKeyed.cfg invariant PROPERTY KeyedOnlyVisible NODEADLOCK)
core_tlc(core_tlc_overlay_hide_before_key WCoreOverlayHideBeforeKey witnesses/WCoreOverlayHideBeforeKey.cfg action PROPERTY NoHideBeforeKey NODEADLOCK)
core_tlc(core_tlc_overlay_hide_while_active WCoreOverlayHideWhileActive witnesses/WCoreOverlayHideWhileActive.cfg action PROPERTY NoHideWhileActive NODEADLOCK)
core_tlc(core_tlc_overlay_loss_kept WCoreOverlayLossKept witnesses/WCoreOverlayLossKept.cfg action PROPERTY LossHides NODEADLOCK)
core_tlc(core_tlc_overlay_hide_steals WCoreOverlayHideSteals witnesses/WCoreOverlayHideSteals.cfg action PROPERTY HideKeepsOthers NODEADLOCK)
core_tlc(core_tlc_overlay_hide_strands WCoreOverlayHideStrands witnesses/WCoreOverlayHideStrands.cfg action PROPERTY HideReturnsKeyboard NODEADLOCK)
core_tlc(core_tlc_overlay_hotkey_hides_unkeyed WCoreOverlayHotkeyHidesUnkeyed witnesses/WCoreOverlayHotkeyHidesUnkeyed.cfg action PROPERTY HotkeyShows NODEADLOCK)
core_tlc(core_tlc_overlay_hotkey_only_shows WCoreOverlayHotkeyOnlyShows witnesses/WCoreOverlayHotkeyOnlyShows.cfg action PROPERTY HotkeyHides NODEADLOCK)
core_tlc(core_tlc_overlay_refused_kept WCoreOverlayRefusedKept witnesses/WCoreOverlayRefusedKept.cfg action PROPERTY RefusedShowHides NODEADLOCK)
core_tlc(core_tlc_overlay_reveal_unchecked WCoreOverlayRevealUnchecked witnesses/WCoreOverlayRevealUnchecked.cfg invariant PROPERTY UnkeyedIsChecked NODEADLOCK)
core_tlc(core_tlc_overlay_key_before_frame WCoreOverlayKeyBeforeFrame witnesses/WCoreOverlayKeyBeforeFrame.cfg invariant PROPERTY NoKeyWhileVeiled NODEADLOCK)
core_tlc(core_tlc_overlay_recover_hidden WCoreOverlayRecoverHidden witnesses/WCoreOverlayRecoverHidden.cfg invariant PROPERTY NoKeyWhileHidden NODEADLOCK)
core_tlc(core_tlc_overlay_switch_gives_back WCoreOverlaySwitchGivesBack witnesses/WCoreOverlaySwitchGivesBack.cfg action PROPERTY SwitchKeepsKeyboard NODEADLOCK)
core_tlc(core_tlc_overlay_switch_kept WCoreOverlaySwitchKept witnesses/WCoreOverlaySwitchKept.cfg invariant PROPERTY SwitchedIsHidden NODEADLOCK)
core_tlc(core_tlc_overlay_stranded WCoreOverlayStranded witnesses/WCoreOverlayStranded.cfg temporal PROPERTY NeverStranded NODEADLOCK)
core_tlc(core_tlc_toggle_afterimage WCoreToggleAfterimage witnesses/WCoreToggleAfterimage.cfg invariant PROPERTY StillIsWhole NODEADLOCK)
core_tlc(core_tlc_toggle_every_show_moves WCoreToggleEveryShowMoves witnesses/WCoreToggleEveryShowMoves.cfg action PROPERTY OnlyTheHotkeyVeilsToAnimate NODEADLOCK)
core_tlc(core_tlc_toggle_stale_frame WCoreToggleStaleFrame witnesses/WCoreToggleStaleFrame.cfg invariant PROPERTY VeiledIsDark NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_overlay_trace_${seed} CoreOverlayTrace CoreOverlayTrace.cfg pass
             WALK core_overlay_walk DATA CoreOverlayTraceData SEED ${seed} STEPS 800)
    core_tlc(core_tlc_toggle_motion_trace_${seed} CoreToggleMotionTrace CoreToggleMotionTrace.cfg pass
             WALK core_overlay_walk DATA CoreToggleMotionTraceData SEED ${seed} STEPS 800)
endforeach()
# Each fault is in the window the walk gives the overlay, or in an input kept from it: the bindings can fail.
core_tlc(core_tlc_overlay_trace_strand CoreOverlayTrace CoreOverlayTrace.cfg invariant PROPERTY Matches
         WALK core_overlay_walk DATA CoreOverlayTraceData SEED 1 STEPS 800 FAULTY strand)
core_tlc(core_tlc_overlay_trace_switchkept CoreOverlayTrace CoreOverlayTrace.cfg deadlock
         WALK core_overlay_walk DATA CoreOverlayTraceData SEED 1 STEPS 800 FAULTY switchkept)
core_tlc(core_tlc_toggle_motion_trace_linger CoreToggleMotionTrace CoreToggleMotionTrace.cfg invariant PROPERTY Matches
         WALK core_overlay_walk DATA CoreToggleMotionTraceData SEED 1 STEPS 800 FAULTY linger)

# An ordinary stop, from the launcher down (CoreStop.tla: boot/ordered_stop.h).
core_tlc(core_tlc_stop CoreStop CoreStop.cfg pass NODEADLOCK)
core_tlc(core_tlc_stop_at_once CoreStop witnesses/WCoreStopKillAtOnce.cfg invariant PROPERTY StepIsWhole NODEADLOCK)
core_tlc(core_tlc_stop_window_cuts CoreStop witnesses/WCoreStopWindowCuts.cfg invariant PROPERTY StepIsWhole NODEADLOCK)
core_tlc(core_tlc_stop_counted_late CoreStop witnesses/WCoreStopCountedLate.cfg invariant PROPERTY LoginIsSaved NODEADLOCK)
core_tlc(core_tlc_stop_short_launcher CoreStop witnesses/WCoreStopShortLauncher.cfg invariant PROPERTY NextFindsNothing NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_stop_trace_${seed} CoreStopTrace CoreStopTrace.cfg pass
             WALK core_ordered_stop_walk DATA CoreStopTraceData SEED ${seed} STEPS 400)
endforeach()
core_tlc(core_tlc_stop_trace_early CoreStopTrace CoreStopTrace.cfg deadlock
         WALK core_ordered_stop_walk DATA CoreStopTraceData SEED 1 STEPS 400 FAULTY early)

# How the overlay comes by its hotkey (CoreOverlayLaunch.tla: window/overlay_launch.h).
core_tlc(core_tlc_overlay_launch CoreOverlayLaunch CoreOverlayLaunch.cfg pass)
core_tlc(core_tlc_overlay_launch_early WCoreOverlayLaunchEarly witnesses/WCoreOverlayLaunchEarly.cfg invariant PROPERTY NothingBeforeSettings NODEADLOCK)
core_tlc(core_tlc_overlay_launch_no_wait WCoreOverlayLaunchNoWait witnesses/WCoreOverlayLaunchNoWait.cfg temporal PROPERTY AlwaysConfigured NODEADLOCK)
core_tlc(core_tlc_overlay_launch_loses_old WCoreOverlayLaunchLosesOld witnesses/WCoreOverlayLaunchLosesOld.cfg action PROPERTY RefusalKeepsTheOld NODEADLOCK)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_overlay_launch_trace_${seed} CoreOverlayLaunchTrace CoreOverlayLaunchTrace.cfg pass
             WALK core_overlay_launch_walk DATA CoreOverlayLaunchTraceData SEED ${seed} STEPS 500)
endforeach()
core_tlc(core_tlc_overlay_launch_trace_losesold CoreOverlayLaunchTrace CoreOverlayLaunchTrace.cfg invariant PROPERTY Matches
         WALK core_overlay_launch_walk DATA CoreOverlayLaunchTraceData SEED 1 STEPS 500 FAULTY losesold)

# The window host's one scratch buffer (WindowScratch.tla, layer 8: window/shared_scratch.h, used by linux.cpp).
core_tlc(core_tlc_window_scratch WindowScratch WindowScratch.cfg pass)
core_tlc(core_tlc_window_scratch_racy WindowScratch witnesses/WScratchRacy.cfg invariant PROPERTY Exclusive)
core_tlc(core_tlc_window_scratch_perslot WindowScratch witnesses/WScratchPerSlot.cfg invariant PROPERTY Bounded)
if(TARGET core_window_scratch_walk)  # Linux only (core/tests/CMakeLists.txt)
    foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
        core_tlc(core_tlc_window_scratch_trace_${seed} WindowScratchTrace WindowScratchTrace.cfg pass
                 WALK core_window_scratch_walk DATA WindowScratchTraceData SEED ${seed} STEPS 300)
    endforeach()
    core_tlc(core_tlc_window_scratch_trace_faulty WindowScratchTrace WindowScratchTrace.cfg invariant PROPERTY Matches
             WALK core_window_scratch_walk DATA WindowScratchTraceData SEED 1 STEPS 300 FAULTY nocas)
endif()

# Rescue view (RescueView.tla, layer 9).
core_tlc(core_tlc_rescue RescueView RescueView.cfg pass)
core_tlc(core_tlc_rescue_chordleak RescueView witnesses/WRescueChordLeak.cfg invariant PROPERTY ChordNeverLeaks)
core_tlc(core_tlc_rescue_scrolloverflow RescueView witnesses/WRescueScrollOverflow.cfg invariant PROPERTY ScrollbackBounded)
core_tlc(core_tlc_rescue_oscunbounded RescueView witnesses/WRescueOscUnbounded.cfg invariant PROPERTY OscBounded)
core_tlc(core_tlc_rescue_cursoroob RescueView witnesses/WRescueCursorOob.cfg invariant PROPERTY CursorInBounds)
core_tlc(core_tlc_rescue_stuckactive RescueView witnesses/WRescueStuckActive.cfg temporal PROPERTY CanRecover)
foreach(seed RANGE 1 ${NEXUS_CORE_TRACE_SEEDS})
    core_tlc(core_tlc_rescue_trace_${seed} RescueViewTrace RescueViewTrace.cfg pass
             WALK core_rescue_walk DATA RescueViewTraceData SEED ${seed} STEPS 200)
endforeach()
core_tlc(core_tlc_rescue_trace_faulty RescueViewTrace RescueViewTrace.cfg deadlock
         WALK core_rescue_walk DATA RescueViewTraceData SEED 1 STEPS 1 FAULTY earlyreturn)
