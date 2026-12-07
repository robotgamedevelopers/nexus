-------------------------- MODULE AppDriversTrace --------------------------
(* Trace validation: binds AppDrivers.tla to a seeded run of the real C++
   Engine Layer A8 components in app/drivers/tests/drivers_walk.cpp. *)
EXTENDS AppDrivers, AppDriversTraceData, TLC

VARIABLE cursor
allTraceVars == <<cursor, vars>>

TraceStep(r) ==
    CASE r.op = "tick" -> Tick
      [] r.op = "fallback" -> SetFallback(r.s, r.val)
      [] r.op = "dirty" ->
            /\ ~dirtyTree
            /\ dirtyTree' = TRUE
            /\ IF r.faultDirty
               THEN /\ loadedFromDirty' = TRUE
                    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                                 committedRev, loadedRev, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer>>
               ELSE /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                                 committedRev, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer>>
      [] r.op = "open" ->
            /\ turnsTotal < MaxTurns
            /\ ~driverDown[r.s]
            /\ ~signInHeld[r.s]
            /\ (r.faultOverlap \/ openTurns[r.s] = 0)
            /\ openTurns[r.s] < 2
            /\ turnsTotal' = turnsTotal + 1
            /\ driverAlive' = [driverAlive EXCEPT ![r.s] = TRUE]
            /\ durableLive' = [durableLive EXCEPT ![r.s] = TRUE]
            /\ openTurns' = [openTurns EXCEPT ![r.s] = @ + 1]
            /\ turnSeq' = [turnSeq EXCEPT ![r.s] = @ + 1]
            /\ returnCarried' = [returnCarried EXCEPT ![r.s] = (returnOwed[r.s] > 0)]
            /\ loadedRev' = [loadedRev EXCEPT ![r.s] = committedRev]
            /\ UNCHANGED <<clock, crashes, queueLen, children, creditsOut, quotaZero, hasFallback, resetAt,
                         wakePending, driverDown, signInHeld, returnOwed, returnLost, sentWhileHeld, badAdminStart,
                         cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                         committedRev, dirtyTree, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer>>
      [] r.op = "queue" -> QueuePrompt(r.s)
      [] r.op = "spawn_child" -> SpawnChild(r.s)
      [] r.op = "finish_child" -> FinishChild(r.s)
      [] r.op = "complete_ok" -> CompleteTurnOk(r.s)
      [] r.op = "quota_limit" ->
            /\ openTurns[r.s] = 1
            /\ clock < MaxTime
            /\ openTurns' = [openTurns EXCEPT ![r.s] = 0]
            /\ creditsOut' = [creditsOut EXCEPT ![r.s] = ~hasFallback[r.s]]
            /\ quotaZero' = [quotaZero EXCEPT ![r.s] = TRUE]
            /\ resetAt' = [resetAt EXCEPT ![r.s] = IF hasFallback[r.s] THEN 0 ELSE clock + 1]
            /\ wakePending' = [wakePending EXCEPT ![r.s] = TRUE]
            /\ driverDown' = [driverDown EXCEPT ![r.s] = ~hasFallback[r.s]]
            /\ mcpWait' = [mcpWait EXCEPT ![r.s] = FALSE]
            /\ returnCarried' = [returnCarried EXCEPT ![r.s] = FALSE]
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen, children,
                         hasFallback, signInHeld, returnOwed, returnLost, sentWhileHeld, badAdminStart,
                         cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                         committedRev, dirtyTree, loadedRev, loadedFromDirty, cancelOnPreempt, staleKilledChild, concurrentSteer>>
      [] r.op = "wake" ->
            /\ turnsTotal < MaxTurns
            /\ wakePending[r.s]
            /\ openTurns[r.s] = 0
            /\ ~signInHeld[r.s]
            /\ (r.faultWake \/ ~IsHeld(r.s))
            /\ turnsTotal' = turnsTotal + 1
            /\ driverAlive' = [driverAlive EXCEPT ![r.s] = TRUE]
            /\ durableLive' = [durableLive EXCEPT ![r.s] = TRUE]
            /\ openTurns' = [openTurns EXCEPT ![r.s] = 1]
            /\ turnSeq' = [turnSeq EXCEPT ![r.s] = @ + 1]
            /\ wakePending' = [wakePending EXCEPT ![r.s] = FALSE]
            /\ creditsOut' = [creditsOut EXCEPT ![r.s] = FALSE]
            /\ resetAt' = [resetAt EXCEPT ![r.s] = 0]
            /\ driverDown' = [driverDown EXCEPT ![r.s] = FALSE]
            /\ returnCarried' = [returnCarried EXCEPT ![r.s] = (returnOwed[r.s] > 0)]
            /\ sentWhileHeld' = IF IsHeld(r.s) THEN TRUE ELSE sentWhileHeld
            /\ UNCHANGED <<clock, crashes, queueLen, children, quotaZero, hasFallback, signInHeld,
                         returnOwed, returnLost, badAdminStart, cliActive, cliPrev,
                         cliVerified, cliCanaryOk, cliUpdating, badCliPromoted, committedRev, dirtyTree,
                         loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer>>
      [] r.op = "admin_start" ->
            /\ driverDown[r.s]
            /\ ~signInHeld[r.s]
            /\ (r.faultAdminZero \/ ((~quotaZero[r.s] \/ hasFallback[r.s]) /\ ~creditsOut[r.s]))
            /\ driverDown' = [driverDown EXCEPT ![r.s] = FALSE]
            /\ badAdminStart' = IF (quotaZero[r.s] /\ ~hasFallback[r.s]) THEN TRUE ELSE badAdminStart
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, signInHeld,
                         returnOwed, returnCarried, returnLost, sentWhileHeld, cliActive, cliPrev,
                         cliVerified, cliCanaryOk, cliUpdating, badCliPromoted, committedRev, dirtyTree,
                         loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer>>
      [] r.op = "crash" ->
            /\ crashes < MaxCrashes
            /\ durableLive[r.s]
            /\ crashes' = crashes + 1
            /\ driverAlive' = [driverAlive EXCEPT ![r.s] = FALSE]
            /\ durableLive' = [durableLive EXCEPT ![r.s] = FALSE]
            /\ openTurns' = [openTurns EXCEPT ![r.s] = 0]
            /\ children' = [children EXCEPT ![r.s] = 0]
            /\ mcpWait' = [mcpWait EXCEPT ![r.s] = FALSE]
            /\ returnCarried' = [returnCarried EXCEPT ![r.s] = FALSE]
            /\ IF r.faultLostReturn
               THEN /\ returnLost' = TRUE
                    /\ returnOwed' = [returnOwed EXCEPT ![r.s] = 0]
               ELSE /\ returnLost' = returnLost
                    /\ returnOwed' = [returnOwed EXCEPT ![r.s] = IF (openTurns[r.s] > 0 \/ @ = 0) /\ @ < MaxTurns + MaxCrashes + 2 THEN @ + 1 ELSE @]
            /\ driverDown' = [driverDown EXCEPT ![r.s] = TRUE]
            /\ UNCHANGED <<clock, turnsTotal, turnSeq, queueLen, creditsOut, quotaZero, hasFallback, resetAt,
                         wakePending, signInHeld, sentWhileHeld, badAdminStart, cliActive, cliPrev, cliVerified,
                         cliCanaryOk, cliUpdating, badCliPromoted, committedRev, dirtyTree, loadedRev,
                         loadedFromDirty, cancelOnPreempt, staleKilledChild, concurrentSteer>>
      [] r.op = "try_cli" ->
            /\ ~cliUpdating
            /\ cliActive = 1
            /\ QuietAll
            /\ IF r.faultCli
               THEN /\ cliActive' = 2
                    /\ cliPrev' = 1
                    /\ cliVerified' = [cliVerified EXCEPT ![2] = r.verified]
                    /\ cliCanaryOk' = [cliCanaryOk EXCEPT ![2] = r.canaryOk]
                    /\ badCliPromoted' = (~r.verified \/ ~r.canaryOk)
                    /\ UNCHANGED <<cliUpdating>>
               ELSE /\ r.verified
                    /\ cliVerified' = [cliVerified EXCEPT ![2] = TRUE]
                    /\ cliCanaryOk' = [cliCanaryOk EXCEPT ![2] = r.canaryOk]
                    /\ IF r.canaryOk
                       THEN /\ cliPrev' = 1 /\ cliActive' = 2 /\ cliUpdating' = FALSE /\ badCliPromoted' = badCliPromoted
                       ELSE /\ cliPrev' = 1 /\ cliActive' = 1 /\ cliUpdating' = FALSE /\ badCliPromoted' = badCliPromoted
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                         committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer>>
      [] r.op = "begin_mcp" ->
            /\ openTurns[r.s] = 1
            /\ ~mcpWait[r.s]
            /\ mcpWait' = [mcpWait EXCEPT ![r.s] = TRUE]
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                         cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                         committedRev, dirtyTree, loadedRev, loadedFromDirty, cancelOnPreempt, staleKilledChild, concurrentSteer>>
      [] r.op = "preempt_mcp" ->
            /\ openTurns[r.s] = 1
            /\ mcpWait[r.s]
            /\ mcpWait' = [mcpWait EXCEPT ![r.s] = FALSE]
            /\ IF r.faultCancelPreempt
               THEN /\ cancelOnPreempt' = TRUE
                    /\ children' = [children EXCEPT ![r.s] = 0]
               ELSE /\ cancelOnPreempt' = cancelOnPreempt
                    /\ UNCHANGED children
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                         creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                         cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                         committedRev, dirtyTree, loadedRev, loadedFromDirty, staleKilledChild, concurrentSteer>>
      [] r.op = "kill_child" ->
            /\ driverAlive[r.s]
            /\ children[r.s] > 0
            /\ IF r.faultKillChild
               THEN /\ staleKilledChild' = TRUE
                    /\ UNCHANGED <<children, wakePending>>
               ELSE /\ staleKilledChild' = staleKilledChild
                    /\ children' = [children EXCEPT ![r.s] = @ - 1]
                    /\ wakePending' = [wakePending EXCEPT ![r.s] = ((openTurns[r.s] = 0 /\ children'[r.s] = 0) \/ @)]
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                         creditsOut, quotaZero, hasFallback, resetAt, driverDown,
                         signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                         cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                         committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, concurrentSteer>>
      [] r.op = "steer_fifo" ->
            /\ openTurns[r.s] = 1
            /\ IF r.faultConcurrentSteer
               THEN concurrentSteer' = TRUE
               ELSE concurrentSteer' = concurrentSteer
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                         cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                         committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild>>
      [] OTHER -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ TraceStep(Trace[cursor'])
    ELSE UNCHANGED allTraceVars
TraceSpec == TraceInit /\ [][TraceNext]_allTraceVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.clock = clock
        /\ r.openTurns = openTurns["s1"]
        /\ r.children = children["s1"]
        /\ r.creditsOut = creditsOut["s1"]
        /\ r.quotaZero = quotaZero["s1"]
        /\ r.hasFallback = hasFallback["s1"]
        /\ r.resetAt = resetAt["s1"]
        /\ r.wakePending = wakePending["s1"]
        /\ r.driverDown = driverDown["s1"]
        /\ r.returnOwed = returnOwed["s1"]
        /\ r.cliActive = cliActive
        /\ r.loadedFromDirty = loadedFromDirty
        /\ r.mcpWait = mcpWait["s1"]
        /\ r.concurrentSteer = concurrentSteer
=============================================================================
