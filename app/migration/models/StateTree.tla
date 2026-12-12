------------------------------- MODULE StateTree -------------------------------
EXTENDS Naturals, Sequences, StateTreeData

VARIABLE i
Init == i = 1
Next == IF i < Len(Trace) THEN i' = i + 1 ELSE UNCHANGED i
Spec == Init /\ [][Next]_i

AllComponentsPublished ==
    /\ Len(Trace) = 3
    /\ Trace[i].cut = i
    /\ Trace[i].stopped
    /\ Trace[i].resumed
    /\ Trace[i].ordered
================================================================================
