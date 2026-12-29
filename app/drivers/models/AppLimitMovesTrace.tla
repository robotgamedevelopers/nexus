------------------------- MODULE AppLimitMovesTrace -------------------------
(* Trace validation: a seeded walk over the real session manager             *)
(* (app/drivers/tests/limit_moves_walk.cpp) is a behaviour of                *)
(* AppLimitMoves.tla. Each record names the step and what the manager shows  *)
(* after it.                                                                 *)
EXTENDS Naturals, Integers, Sequences, FiniteSets, AppLimitMovesTraceData
VARIABLES acct, sent, peer, open, cut, q, ended, waits, tried, held, stopped, doomed, goes, pinned, i
M == INSTANCE AppLimitMoves WITH Accounts <- {1, 2, 3}, MaxSent <- 1000, Fault <- "none"
ASSUME Len(Trace) >= 1
Step(r) ==
    CASE r.op = "person" -> M!Send(FALSE) [] r.op = "peer" -> M!Send(TRUE)
      [] r.op = "answer" -> M!Answer [] r.op = "refused" -> M!Refused(FALSE) [] r.op = "refused+reset" -> M!Refused(TRUE)
      [] r.op = "move" -> M!Move(r.to) [] r.op = "leave" -> M!Leave [] r.op = "choose" -> M!Choose(r.to)
      [] r.op = "reset" -> M!Reset [] r.op = "stop" -> M!Stop [] r.op = "stopends" -> M!StopEnds
      [] r.op = "crash" -> M!Crash [] r.op = "poll" -> M!Poll [] r.op = "pin" -> M!Pin [] r.op = "unpin" -> M!Unpin
      [] OTHER -> FALSE
Becomes(r) == /\ acct' = r.acct /\ open' = r.open /\ cut' = r.cut /\ q' = r.q /\ waits' = r.waits /\ tried' = r.tried
              /\ stopped' = r.stopped /\ held' = r.held
              /\ pinned' = r.pinned /\ (r.op \in {"choose", "pin", "unpin"} \/ UNCHANGED pinned)
traceVars == <<acct, sent, peer, open, cut, q, ended, waits, tried, held, stopped, doomed, goes, pinned, i>>
TraceInit == M!Init /\ acct = 1 /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ i' = i + 1
End == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ End]_traceVars
TraceNotLost == M!NotLost
TraceNotDoubled == M!NotDoubled
TraceWaitsIdle == M!WaitsIdle
TraceNoEndlessLoop == M!NoEndlessLoop
TraceStopEndsIt == M!StopEndsIt
TracePinnedStays == M!PinnedStays
TraceOncePerChange == M!OncePerChange
=============================================================================
