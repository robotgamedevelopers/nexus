------------------------- MODULE GoalQueueTrace -------------------------
EXTENDS Naturals, Sequences, GoalQueueTraceData
VARIABLES s,i
Q == INSTANCE GoalQueue WITH Cap <- TraceCap, Fault <- "none"

(* The walk decodes real driver JSON and sparse index vectors. Its actual
   projection cannot distinguish two identical text origins without the mark. *)
Show(g) == [parts |-> Len(g), goal |-> g = Q!Goal, interrupt |-> g = Q!Interrupted]
ShowAll(gs) == [j \in DOMAIN gs |-> Show(gs[j])]
Expected(x) == [waiting |-> ShowAll(x.waiting), queued |-> ShowAll(x.queued),
    written |-> ShowAll(x.written), opened |-> ShowAll(x.opened), joining |-> x.joining,
    stopping |-> x.stopping,
    wire |-> [j \in DOMAIN x.wire |-> [kind |-> x.wire[j].kind, item |-> Show(x.wire[j].group)]]]
vars == <<s,i>>
TraceInit == Q!Init /\ i = 0
Step == /\ i < Len(Trace)
        /\ LET a == Trace[i+1].action IN Q!Enabled(s,a) /\ s' = Q!Run(s,a)
        /\ i' = i+1
End == i = Len(Trace) /\ UNCHANGED vars
TraceSpec == TraceInit /\ [][Step \/ End]_vars
Matches == i = 0 \/ Expected(s) = Trace[i].seen
AtomicGoal == Q!AtomicGoal
GoalsAccounted == Q!GoalsAccounted
=========================================================================
