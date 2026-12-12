------------------------ MODULE GameUiSurfaceTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC verifies seeded walks of the real C++ UiTestHarness *)
(* against GameUiSurface.tla (Mode = "good" for normal traces; witness       *)
(* configs in witnesses/ check faulted traces against named invariants).     *)
(***************************************************************************)
EXTENDS GameUiSurface, GameUiSurfaceTraceData, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

TraceStep(r) ==
    CASE r.op = "mount_good"       -> MountGood
      [] r.op = "edit_draft"       -> EditDraft
      [] r.op = "reload_good"      -> ReloadGood
      [] r.op = "reload_broken"    -> ReloadBroken
      [] r.op = "locked_violation" -> LockedRuleAttempt
      [] r.op = "unwatched_write"  -> UnwatchedWrite
      [] r.op = "watched_write"    -> WatchedWrite
      [] r.op = "watch_wake_eval"  -> WatchWakeEval
      [] r.op = "save_handover"    -> SaveHandover
      [] r.op = "restore_handover" -> RestoreHandover(r.corrupt)
      [] r.op = "click_fix"        -> ClickFixBanner
      [] OTHER                     -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ TraceStep(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    /\ hasLastGood = Trace[cursor].hasLastGood
    /\ lastGoodRev = Trace[cursor].lastGoodRev
    /\ bannerActive = Trace[cursor].bannerActive
    /\ bannerHasFix = Trace[cursor].bannerHasFix
    /\ draftRev = Trace[cursor].draftRev
    /\ draftSavedRev = Trace[cursor].draftSavedRev
    /\ lockedIntact = Trace[cursor].lockedIntact
    /\ evalCount = Trace[cursor].evalCount
    /\ watchedDirty = Trace[cursor].watchedDirty
    /\ lastUnwatchedWoke = Trace[cursor].lastUnwatchedWoke
    /\ handoverHasDraft = Trace[cursor].handoverHasDraft
    /\ handoverDraftRev = Trace[cursor].handoverDraftRev
    /\ lastOp = Trace[cursor].op
=============================================================================
