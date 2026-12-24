--------------------------- MODULE GrokRefusalTrace ---------------------------
(***************************************************************************)
(* TLC checks that a trace of the real session manager and Grok adapter is *)
(* a behaviour of GrokRefusal.tla: app/drivers/tests/grok_refusal_walk.cpp *)
(* writes each step and the code's own state after it. The seam: Grok and  *)
(* the clock, in ticks of half the code's wait, are the walk's.            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, GrokRefusalTraceData

VARIABLES out, turn, turns, waiting, waited, question, late, told, truth, i

M == INSTANCE GrokRefusal WITH MaxTurns <- TraceMaxTurns, Wait <- 2, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "provider" -> M!Provider
      [] r.op = "open"     -> M!Open
      [] r.op = "works"    -> M!Works
      [] r.op = "refused"  -> M!Refused
      [] r.op = "answered" -> M!Answered
      [] r.op = "late"     -> M!LateAnswer
      [] r.op = "tick"     -> M!Tick
      [] OTHER             -> FALSE

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ (turn # 0) = r.open /\ waiting = r.waiting /\ (question # "none") = r.asked
             /\ (turn = 0 /\ turns > 0) => told = r.told

traceVars == <<out, turn, turns, waiting, waited, question, late, told, truth, i>>

TraceInit == M!Init /\ out = FALSE /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

Bounded == M!Bounded
AskedWhileWaiting == M!AskedWhileWaiting
OutOnlyWhenSaid == M!OutOnlyWhenSaid
QuestionForWaiting == M!QuestionForWaiting
=============================================================================
