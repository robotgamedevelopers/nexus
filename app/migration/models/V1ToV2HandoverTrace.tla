------------------------- MODULE V1ToV2HandoverTrace -------------------------
(* Trace validation: binds V1ToV2Handover.tla to seeded runs of the real C++17
   nexus::app::migration::HandoverEngine in app/migration/tests/migration_walk.cpp. *)
EXTENDS V1ToV2Handover, V1ToV2HandoverTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

RunStep(r) ==
    CASE r.op = "dry_run_begin"       -> DryRunVerify
      [] r.op = "dry_run_end"         -> FinishDryRun
      [] r.op = "quiesce"             -> BeginQuiesce
      [] r.op = "snapshot"            -> CaptureV1Snapshot
      [] r.op = "begin_import"        -> BeginImport
      [] r.op = "import_domain"       -> ImportDomain(r.domain)
      [] r.op = "enter_probation"     -> EnterCutoverProbation
      [] r.op = "concurrent_v1_write" -> ConcurrentV1Write
      [] r.op = "abort_concurrent_v1" -> AbortOnConcurrentV1Mutation
      [] r.op = "abort_pre"           -> AbortPreCutover
      [] r.op = "v1_unbootable"       -> InjectV1Unbootable
      [] r.op = "stage_units"         -> StageServiceUnits
      [] r.op = "l3_commit"           -> L3Commit
      [] r.op = "unfence"             -> RemoveFence
      [] r.op = "pass_health"         -> CommitMarker
      [] r.op = "fail_activation"     -> FailActivationAndRollback
      [] r.op = "fail_health"         -> FailHealthGateAndRollback
      [] r.op = "v1_write"            -> V1AcceptLiveWrite
      [] r.op = "v2_write"            -> V2AcceptLiveWrite
      [] r.op = "faulty_unhealthy"    -> FaultyPromoteUnhealthy
      [] r.op = "faulty_split"        -> FaultySplitBrainWrite
      [] OTHER                        -> FALSE

\* As Next: a running engine's step keeps stopped and is refused once the engine failed stop; the fail stops
\* and the boot's recovery set it.
Step(r) ==
    CASE r.op = "fence_remove_failed" -> ~stopped /\ FenceRemovalFails
      [] r.op = "marker_write_failed" -> ~stopped /\ MarkerWriteLost
      [] r.op = "marker_write_uncertain" -> ~stopped /\ MarkerWriteUncertain
      [] r.op = "recover_committed"   -> RecoverCommitted
      [] r.op = "recover_rollback"    -> RecoverRollback
      [] OTHER                        -> ~stopped /\ RunStep(r) /\ UNCHANGED stopped

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.phase = phase
        /\ r.activeEngine = activeEngine
        /\ r.serviceOwner = serviceOwner
        /\ r.v1DiskHash = v1DiskHash
        /\ r.v1BaselineHash = v1BaselineHash
        /\ r.v1Bootable = v1Bootable
        /\ r.v1ConcurrentDirty = v1ConcurrentDirty
        /\ r.a2Committed = a2Committed
        /\ r.l3LastGood = l3LastGood
        /\ r.l3Probation = l3Probation
        /\ r.cutoverMarker = cutoverMarker
        /\ r.v2Fenced = v2Fenced
        /\ r.v1EpochWrites = v1EpochWrites
        /\ r.v2LiveWrites = v2LiveWrites
=============================================================================
