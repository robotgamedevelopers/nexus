-------------------------- MODULE AppDriversTrace --------------------------
(* Trace validation: binds AppDrivers.tla directly via INSTANCE (Fault = "none")
   to a seeded run of the real C++ Engine Layer A8 components in
   app/drivers/tests/drivers_walk.cpp. Zero inline transitions, zero shadow fields,
   zero fault flags. A walk ends with the step whose commit the store failed (fail_stop), as the engine then stops. *)
EXTENDS Naturals, Sequences, TLC, AppDriversTraceData

CONSTANTS Sessions, MaxTurns, MaxTime, MaxCrashes

VARIABLES clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
          children, stoppedChildren, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
          signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified, cliCanaryOk,
          cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, steerKept, steerKeptHist,
          ackAwait, steerLive, q, nextId, openedId, tooLargeKept, noticed, storeOk, storedOpen, storedSeq,
          storedOut, sentSeq, steerAfterCommit, stopped, wakesQueued, openWake, peerSteered, cursor

M == INSTANCE AppDrivers WITH Fault <- "none", OpenFailures <- FALSE, CommitFailures <- TRUE

allTraceVars == <<cursor, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                  queueLen, children, stoppedChildren, creditsOut, quotaZero, hasFallback, resetAt, wakePending,
                  driverDown, signInHeld, returnOwed, returnCarried, cliActive, cliPrev,
                  cliVerified, cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue,
                  steerKept, steerKeptHist, ackAwait, steerLive, q, nextId, openedId, tooLargeKept, noticed,
                  storeOk, storedOpen, storedSeq, storedOut, sentSeq, steerAfterCommit,
                  stopped, wakesQueued, openWake, peerSteered>>

TraceStep(r) ==
    CASE r.op = "tick"         -> M!Tick
      [] r.op = "fallback"     -> M!SetFallback(r.s, r.val)
      [] r.op = "open"         -> M!OpenHumanTurn(r.s)
      [] r.op = "queue"        -> M!QueuePrompt(r.s, FALSE)
      [] r.op = "take_queued"  -> M!TakeQueued(r.s)
      [] r.op = "spawn_child"  -> M!SpawnChild(r.s)
      [] r.op = "finish_child" -> M!FinishChild(r.s)
      [] r.op = "finish_child_quiet" -> M!FinishChildQuiet(r.s)
      [] r.op = "complete_ok"  -> M!CompleteTurnOk(r.s)
      [] r.op = "quota_limit"  -> M!HitQuotaLimit(r.s, ~r.val)
      [] r.op = "meter_quota"  -> M!MeterUpdate(r.s, r.val)
      [] r.op = "wake"         -> M!LiftCreditHoldWake(r.s)
      [] r.op = "credit_reset" -> M!CreditReset(r.s)
      [] r.op = "admin_start"  -> M!AdminStart(r.s)
      [] r.op = "crash"        -> M!CrashOrCutDriver(r.s)
      [] r.op = "try_cli"      -> M!TryUpdateCli(r.verified, r.canaryOk)
      [] r.op = "begin_mcp"    -> M!BeginMcpWait(r.s)
      [] r.op = "preempt_mcp"  -> M!PersonSteerPreemptMcp(r.s)
      [] r.op = "kill_child"   -> M!KillChild(r.s)
      [] r.op = "steer_fifo"   -> M!BackToBackSteer(r.s)
      [] r.op = "person_stop"  -> M!PersonStop(r.s)
      [] r.op = "driver_wake"  -> M!DriverWake(r.s)
      [] r.op = "sign_out"     -> M!SignOut(r.s)
      [] r.op = "sign_in"      -> M!SignIn(r.s)
      [] r.op = "peer_steer"   -> M!PeerSteer(r.s)
      [] r.op = "fail_stop"    -> M!FailStop(r.s)
      [] OTHER -> FALSE

TraceInit == M!Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ TraceStep(Trace[cursor'])
         /\ M!ChildCancellation
         \* A crash commits or fails (CrashOrCutDriver): the store's state the walk read decides which.
         /\ storeOk' = Trace[cursor'].storeOk
    ELSE UNCHANGED allTraceVars
TraceSpec == TraceInit /\ [][TraceNext]_allTraceVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.clock = clock
        /\ r.driverAlive = driverAlive["s1"]
        /\ r.openTurns = openTurns["s1"]
        /\ r.children = children["s1"]
        /\ r.stoppedChildren = stoppedChildren["s1"]
        /\ r.creditsOut = creditsOut["s1"]
        /\ r.quotaZero = quotaZero["s1"]
        /\ r.hasFallback = hasFallback["s1"]
        /\ r.resetAt = resetAt["s1"]
        /\ r.wakePending = wakePending["s1"]
        /\ r.driverDown = driverDown["s1"]
        /\ r.returnOwed = returnOwed["s1"]
        /\ r.returnCarried = returnCarried["s1"]
        /\ r.cliActive = cliActive
        /\ r.mcpWait = mcpWait["s1"]
        /\ r.inFlightSteers = inFlightSteers["s1"]
        /\ r.signInHeld = signInHeld["s1"]
        /\ r.stopped = stopped["s1"]
        /\ r.wakesQueued = wakesQueued["s1"]
        /\ r.queueLen = queueLen["s1"]
        /\ (r.openTurns = 1 => r.openWake = openWake["s1"])
        \* Row 3.8: the store's copy of the record, read back from the store after the step, and the store's state; a
        \* step whose commit failed (fail_stop) wrote no line to the driver.
        /\ r.storeOk = storeOk
        /\ r.storedOpen = storedOpen["s1"]
        /\ r.storedSeq = storedSeq["s1"]
        /\ r.storedOut = storedOut["s1"]
        /\ r.storeOk \/ r.wrote = 0

TraceTypeOK == M!TypeOK
TraceOneTurn == M!OneTurn
TraceNothingSentWhileHeld == M!NothingSentWhileHeld
TraceAdminStartRespectsZeroQuota == M!AdminStartRespectsZeroQuota
TraceVerifiedCliOnly == M!VerifiedCliOnly
TraceSteersSerializedFifo == M!SteersSerializedFifo
TraceReturnCarriedRequiresOwed == M!ReturnCarriedRequiresOwed
TraceNoChildrenWhenDown == M!NoChildrenWhenDown
TraceNoQueuedPromptLost == M!NoQueuedPromptLost
TraceSteerRecordsKept == M!SteerRecordsKept
TraceNoPhantomSteer == M!NoPhantomSteer
TraceWakeNeverQueued == M!WakeNeverQueued
TraceStoppedOpensNothing == M!StoppedOpensNothing
TraceStopEndsDriver == M!StopEndsDriver
TraceSignedOutOpensNothing == M!SignedOutOpensNothing
TraceNothingSentUnlessStored == M!NothingSentUnlessStored
TraceSteerSentAfterCommit == M!SteerSentAfterCommit
TraceHoldLiftStored == M!HoldLiftStored
TraceTurnShownIsStored == M!TurnShownIsStored
=============================================================================
