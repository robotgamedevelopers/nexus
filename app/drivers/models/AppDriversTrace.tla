-------------------------- MODULE AppDriversTrace --------------------------
(* Trace validation: binds AppDrivers.tla directly via INSTANCE (Fault = "none")
   to a seeded run of the real C++ Engine Layer A8 components in
   app/drivers/tests/drivers_walk.cpp. Zero inline transitions, zero fault flags. *)
EXTENDS Naturals, Sequences, TLC, AppDriversTraceData

CONSTANTS Sessions, MaxTurns, MaxTime, MaxCrashes

VARIABLES clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
          children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
          signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
          cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
          committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt,
          staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts, cursor

M == INSTANCE AppDrivers WITH Fault <- "none"

allTraceVars == <<cursor, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                  children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                  signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                  cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                  committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt,
                  staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts>>

TraceStep(r) ==
    CASE r.op = "tick"         -> M!Tick
      [] r.op = "fallback"     -> M!SetFallback(r.s, r.val)
      [] r.op = "dirty"        -> M!EditDirtyTree(r.s)
      [] r.op = "open"         -> M!OpenHumanTurn(r.s)
      [] r.op = "queue"        -> M!QueuePrompt(r.s)
      [] r.op = "spawn_child"  -> M!SpawnChild(r.s)
      [] r.op = "finish_child" -> M!FinishChild(r.s)
      [] r.op = "complete_ok"  -> M!CompleteTurnOk(r.s)
      [] r.op = "quota_limit"  -> M!HitQuotaLimit(r.s)
      [] r.op = "wake"         -> M!LiftCreditHoldWake(r.s)
      [] r.op = "admin_start"  -> M!AdminStart(r.s)
      [] r.op = "crash"        -> M!CrashOrCutDriver(r.s)
      [] r.op = "try_cli"      -> M!TryUpdateCli(r.verified, r.canaryOk)
      [] r.op = "begin_mcp"    -> M!BeginMcpWait(r.s)
      [] r.op = "preempt_mcp"  -> M!PersonSteerPreemptMcp(r.s)
      [] r.op = "kill_child"   -> M!KillChild(r.s)
      [] r.op = "steer_fifo"   -> M!BackToBackSteer(r.s)
      [] OTHER -> FALSE

TraceInit == M!Init /\ cursor = 1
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
        /\ r.unackedCrash = unackedCrash["s1"]
        /\ r.expectedChildren = expectedChildren["s1"]
        /\ r.activePrompts = activePrompts["s1"]
        /\ r.loadedRev = loadedRev["s1"]

TraceTypeOK == M!TypeOK
TraceOneTurn == M!OneTurn
TraceNothingSentWhileHeld == M!NothingSentWhileHeld
TraceAdminStartRespectsZeroQuota == M!AdminStartRespectsZeroQuota
TraceVerifiedCliOnly == M!VerifiedCliOnly
TraceNoLostTurnReturn == M!NoLostTurnReturn
TraceInstructionsCommittedOnly == M!InstructionsCommittedOnly
TraceNoCancelOnPersonPreempt == M!NoCancelOnPersonPreempt
TraceKilledSubagentsCleared == M!KilledSubagentsCleared
TraceSteersSerializedFifo == M!SteersSerializedFifo
=============================================================================
