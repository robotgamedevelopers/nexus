------------------------------ MODULE BusTick ------------------------------
EXTENDS Naturals, FiniteSets

\* One tick in BusEngine::tick. A competing writer can consume any subset
\* of due wakes, or change unrelated metadata and leave every wake due.
CONSTANTS Wakes, AccumulateRetries
VARIABLES due, staged, reported, committed, phase
vars == <<due, staged, reported, committed, phase>>

Init ==
    /\ due = Wakes
    /\ staged = {}
    /\ reported = 0
    /\ committed = {}
    /\ phase = "prepare"

Prepare ==
    /\ phase = "prepare"
    /\ staged' = due
    /\ reported' = Cardinality(due) + (IF AccumulateRetries THEN reported ELSE 0)
    /\ phase' = "commit"
    /\ UNCHANGED <<due, committed>>

Conflict ==
    /\ phase = "commit"
    /\ due' \in SUBSET due
    /\ phase' = "prepare"
    /\ UNCHANGED <<staged, reported, committed>>

Commit ==
    /\ phase = "commit"
    /\ committed' = staged
    /\ due' = due \ staged
    /\ phase' = "done"
    /\ UNCHANGED <<staged, reported>>

Next == Prepare \/ Conflict \/ Commit \/ (phase = "done" /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
CountsOnlyCommitted == phase = "done" => reported = Cardinality(committed)
============================================================================
