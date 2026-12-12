------------------------------ MODULE TurnCost ------------------------------
EXTENDS Integers, Sequences, TurnCostData

\* One supervisor, the events of tests/server/turn_cost_walk.cpp. Integer
\* units stand for USD. -1 stands for no quote. A live sample never enters
\* this stream: the supervisor supplies only final, complete totals.
VARIABLES i, previous, charge
vars == <<i, previous, charge>>
Init == i = 0 /\ previous = -1 /\ charge = -1

Advance ==
    /\ i < Len(Trace)
    /\ i' = i + 1
    /\ LET event == Trace[i + 1] IN
       /\ previous' = CASE event.kind = "fresh" -> 0
                        [] event.kind = "resume" -> -1
                        [] event.kind = "done" -> event.total
       /\ charge' = IF event.kind = "done" /\ previous >= 0 /\ event.total >= previous
                    THEN event.total - previous ELSE -1

Next == Advance \/ (i = Len(Trace) /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
TraceMatches == i = 0 \/ charge = Trace[i].charge
=============================================================================
