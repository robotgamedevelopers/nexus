--------------------------- MODULE AppCutMailTrace ---------------------------
(***************************************************************************)
(* Trace validation: a trace of the C++ bus, wake sink and session manager *)
(* over one store, written by app/tests/cut_mail_walk.cpp, is a behaviour  *)
(* of AppCutMail.tla. Each record names the step and what the code holds   *)
(* after it. The seam: the fake driver process, the clock, and the join of *)
(* the two at a server's start, which the walk makes as                    *)
(* UnifiedServerEngine::open_components does (engine_restart_stop_test.cpp *)
(* tests the engine's own).                                                *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, AppCutMailTraceData

VARIABLES stage, steered, again, writes, marked, open, nonPeer, stopped, restarts, claims, local, heldQ, priority, waiting, sent, batch, woken, cuts, i

M == INSTANCE AppCutMail WITH Msgs <- 1..TraceMsgs, MaxRestarts <- Len(Trace), Holds <- TraceHolds, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"    -> M!Send(r.m)
      [] r.op = "end"     -> M!EndTurn
      [] r.op = "stop"    -> M!Stop
      [] r.op = "person"  -> M!Person
      [] r.op = "restart" -> M!Restart
      [] OTHER            -> FALSE

TraceMatches ==
    /\ TraceOrder = M!RecoveryQueue(TraceHolds, <<1>>, <<2>>)
    /\ i > 1 => LET r == Trace[i - 1] IN
             /\ stage = r.stage /\ writes = r.writes /\ marked = r.marked
             /\ claims = r.claims /\ local = r.local /\ heldQ = r.heldQ /\ batch = r.batch
             /\ heldQ = r.durableHeld /\ r.retained
             /\ open = r.open /\ nonPeer = r.nonPeer /\ stopped = r.stopped

traceVars == <<stage, steered, again, writes, marked, open, nonPeer, stopped, restarts, claims, local, heldQ, priority, waiting, sent, batch, woken, cuts, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
OneOwner == M!OneOwner
ReplayFirst == M!ReplayFirst
OncePerCut == M!OncePerCut
AgainSaysSo == M!AgainSaysSo
NeverMarksFirst == M!NeverMarksFirst
WaitsOnlyStopped == M!WaitsOnlyStopped
StoppedIsNotWoken == M!StoppedIsNotWoken
=============================================================================
