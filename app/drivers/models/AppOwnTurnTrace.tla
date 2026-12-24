---------------------------- MODULE AppOwnTurnTrace ----------------------------
(***************************************************************************)
(* Trace validation: a trace of the C++ session manager and its Claude     *)
(* adapter, written by app/drivers/tests/own_turn_walk.cpp, is a behaviour *)
(* of AppOwnTurn.tla. The seam is Claude itself: the walk plays it, one    *)
(* turn at a time, and folds what it is written while its own turn runs,   *)
(* as the CLI does (claude-2.1.322-steer-fold.jsonl).                      *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, AppOwnTurnTraceData

VARIABLES claude, turn, waits, heldRun, heldDone, hold, stopped, had, folded, misended, late, i

M == INSTANCE AppOwnTurn WITH MaxHeld <- 2, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "ownstart"  -> M!OwnStart
      [] r.op = "ownend"    -> M!OwnEnd
      [] r.op = "person"    -> M!Person
      [] r.op = "promptend" -> M!PromptEnd
      [] r.op = "throttled" -> M!Throttled
      [] r.op = "holdends"  -> M!HoldEnds
      [] r.op = "stop"      -> M!Stop
      [] r.op = "dies"      -> M!Dies
      [] OTHER              -> FALSE

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ claude = r.claude /\ turn = r.turn /\ waits = r.waits /\ hold = r.hold /\ stopped = r.stopped
             /\ M!Held = r.held /\ M!Busy = r.busy

traceVars == <<claude, turn, waits, heldRun, heldDone, hold, stopped, had, folded, misended, late, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
NeverFolded == M!NeverFolded
OwnResultEndsItsOwn == M!OwnResultEndsItsOwn
StoppedIsNotSent == M!StoppedIsNotSent
NeverStuck == M!NeverStuck
WaitsBehindOwn == M!WaitsBehindOwn
=============================================================================
