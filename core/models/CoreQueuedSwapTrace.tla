------------------------ MODULE CoreQueuedSwapTrace ------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real Daemon and        *)
(* Supervisor (core/supervisor/), with a scripted application peer, is a   *)
(* behaviour of CoreQueuedSwap.tla. core/tests/queued_swap_walk.cpp writes *)
(* CoreQueuedSwapTraceData.tla: Trace[1] the start, then one record per    *)
(* step (a frame a second of the daemon's clock, a swap queued in          *)
(* swap.next, the peer's next drain answer changed), each with the code's  *)
(* state after it: the queue's files, the daemon's claim, refusal time and *)
(* retry time (read through DaemonWalkAccess), and whether the supervisor  *)
(* is idle. Each step must take the record's action and reach the         *)
(* record's state: a step the spec cannot take is a deadlock, which a      *)
(* faulty walk (--faulty-retryforever: the daemon's deferral skipped) must *)
(* reach. Every clock and time is in whole seconds from the walk's start.  *)
(***************************************************************************)
EXTENDS CoreQueuedSwap, CoreQueuedSwapTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "frame"   -> Frame
      [] r.op = "publish" -> Publish
      [] r.op = "answer"  -> Answer(r.answer)
      [] OTHER            -> FALSE

State(r) ==
    /\ clock = r.clock
    /\ pending = r.pending /\ claimed = r.claimed /\ dispatched = r.dispatched
    /\ since = r.since /\ retryAt = r.retryAt
    /\ swapping = r.swapping /\ answer = r.answer

Matches == State(Trace[cursor])

TraceInit == Init /\ cursor = 1 /\ State(Trace[1])
TraceNext == IF cursor < Len(Trace)
    THEN LET r == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ Step(r)
         /\ clock' = r.clock
         /\ pending' = r.pending /\ claimed' = r.claimed /\ dispatched' = r.dispatched
         /\ since' = r.since /\ retryAt' = r.retryAt
         /\ swapping' = r.swapping /\ answer' = r.answer
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
