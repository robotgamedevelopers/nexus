-------------------------- MODULE PressedLookTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of what the window shows for  *)
(* a press (src/frame_host.cpp submit, FrameHost::cursorShown,             *)
(* FrameHost::settlePressed, View::goal), driven by                        *)
(* tests/window/pressed_look_walk.cpp, is a behaviour of PressedLook.tla   *)
(* with no fault. Each record names a step and the state after it: the     *)
(* server's (the walk's), what the window last heard (the walk's last      *)
(* published state), the window's sent bubbles (View::outgoing), the look  *)
(* of its cursor (View::cursor) and its goal (View::goal). A step the spec *)
(* cannot take to that state, or a look or a goal not the spec's, is a     *)
(* deadlock; every invariant of PressedLook is checked on the trace.       *)
(*                                                                         *)
(* The seam: the walk plays the person (FrameHost's submit for a prompt or *)
(* `/goal <text>`, its stop), the server (each action applied in order,   *)
(* taken or refused with an answer, the AI's turns, a native goal's        *)
(* report) and the link (FakeLink: each state handed over whole with       *)
(* pollLink). What the window holds and shows is FrameHost's.             *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, PressedLookTraceData

VARIABLES sTurn, sGoal, applied, answers, acts, hTurn, hGoal, hApplied, hAnswers, outgoing, pgoal, pans, stopping, pending, i

P == INSTANCE PressedLook WITH MaxAct <- TraceMaxAct, MaxAns <- TraceMaxAns, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"   -> P!PressSend
      [] r.op = "goal"   -> P!PressGoal(r.x)
      [] r.op = "stop"   -> P!PressStop
      [] r.op = "new"    -> P!PressNew
      [] r.op = "apply"  -> P!Apply
      [] r.op = "ends"   -> P!TurnEnds
      [] r.op = "work"   -> P!Work
      [] r.op = "report" -> P!GoalReport
      [] r.op = "hear"   -> P!Hear
      [] OTHER           -> FALSE

\* The code's state, and its look and goal the spec's for it (the hidden pressed goal and its answers follow from Next).
Is(r) ==
    /\ sTurn = r.sTurn /\ sGoal = r.sGoal /\ applied = r.applied /\ answers = r.answers /\ Len(acts) = r.n
    /\ hTurn = r.hTurn /\ hGoal = r.hGoal /\ hApplied = r.hApplied /\ hAnswers = r.hAnswers /\ outgoing = r.outgoing
    /\ P!Look = r.look /\ P!Overlay = r.overlay /\ (pending # 0) = r.pending

IsNext(r) ==
    /\ sTurn' = r.sTurn /\ sGoal' = r.sGoal /\ applied' = r.applied /\ answers' = r.answers /\ Len(acts') = r.n
    /\ hTurn' = r.hTurn /\ hGoal' = r.hGoal /\ hApplied' = r.hApplied /\ hAnswers' = r.hAnswers
    /\ outgoing' = r.outgoing
    /\ (P!Look)' = r.look /\ (P!Overlay)' = r.overlay /\ (pending' # 0) = r.pending

traceVars == <<sTurn, sGoal, applied, answers, acts, hTurn, hGoal, hApplied, hAnswers, outgoing, pgoal, pans, stopping, pending, i>>

\* The walk's first record is the window's first state (op "init"): Init.
TraceInit == P!Init /\ Is(Trace[1]) /\ i = 2

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ IsNext(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The code's state after record i - 1.
TraceMatches == Is(Trace[i - 1])

TypeOK == P!TypeOK
GreyFromServerIdle == P!GreyFromServerIdle
PressedIsNeverGrey == P!PressedIsNeverGrey
PressEndsWhenHeld == P!PressEndsWhenHeld
GoalClears == P!GoalClears
GoalShown == P!GoalShown
PendingIsActive == P!PendingIsActive
PendingEndsWhenHeard == P!PendingEndsWhenHeard
=============================================================================
