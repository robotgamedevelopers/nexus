-------------------------- MODULE AppSessionGoalTrace --------------------------
(* A trace of the C++ session manager with a Codex driver (AppSessionGoalTraceData.tla, written by             *)
(* app/drivers/tests/session_goal_walk.cpp) is a behaviour of AppSessionGoal.tla. Each record names the step   *)
(* and the goal after it, as the session shows it and as its stored record holds it. The walk plays Codex: its *)
(* goal, its notifications, and the moments it reads the question and writes the answer. A step the model      *)
(* cannot take is a deadlock.                                                                                  *)
EXTENDS Naturals, Sequences, AppSessionGoalTraceData

VARIABLES held, up, asked, answer, wire, rev, last, shown, changes, deaths, i

M == INSTANCE AppSessionGoal WITH Goals <- {"g1", "g2"}, MaxChanges <- 0, MaxDeaths <- 0, Fault <- "none"

Step(r) ==
    CASE r.op = "attach" -> M!Attach
      [] r.op = "change" -> M!Change(r.v)
      [] r.op = "look"   -> M!Look
      [] r.op = "answer" -> M!Answer
      [] r.op = "read"   -> M!Read
      [] r.op = "die"    -> M!Die
      [] r.op = "reopen" -> M!Reopen
      [] r.op = "clear"  -> M!Clear
      [] OTHER           -> FALSE

traceVars == <<held, up, asked, answer, wire, rev, last, shown, changes, deaths, i>>
TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TraceMatches == i > 1 => LET r == Trace[i - 1] IN shown = r.shown /\ shown = r.stored /\ asked = r.asked
TypeOK == M!TypeOK
ShownIsHeld == M!ShownIsHeld
=============================================================================
