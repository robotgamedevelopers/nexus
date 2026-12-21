------------------------- MODULE GameViewsReloadTrace -------------------------
EXTENDS GameViewsReload, GameViewsReloadTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "add_ephemeral"    -> AddEphemeral(r.keyArg)
      [] r.op = "clean_swap"       -> CleanSwap(r.nextGen, r.nextKeys)
      [] r.op = "reject_broken"    -> RejectBroken
      [] r.op = "refuse_locked"    -> RefuseLocked
      [] r.op = "valid_palette"    -> ApplyValidPalette(r.palArg)
      [] r.op = "publish_untested" -> FaultPublishUntested(r.nextGen)
      [] r.op = "drop_last_good"   -> FaultDropLastGood
      [] r.op = "bypass_locked"    -> FaultLockedBypass
      [] r.op = "torn_ui_state"    -> FaultTornUiState(r.nextGen)
      [] OTHER                     -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ liveGen = r.liveGen
    /\ lastGoodGen = r.lastGoodGen
    /\ liveTested = r.liveTested
    /\ liveKeys = r.liveKeys
    /\ ephemeralKeys = r.ephemeralKeys
    /\ lockedIntact = r.lockedIntact
    /\ layerPalette = r.layerPalette
    /\ readerBundleGen = r.readerBundleGen
    /\ readerThemeGen = r.readerThemeGen
=============================================================================
