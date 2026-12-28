--------------------------- MODULE DescriptorSlots ---------------------------
(***************************************************************************)
(* Which jobs that hold a descriptor run and which wait (row 1.11 with row *)
(* 3.8; app/engine/descriptor_slots.h, called by AsyncJobCoordinator).     *)
(* A job finds a slot free and starts, or waits. When one ends, its slot   *)
(* goes at once to the waiting job whose AI has the fewest running, the    *)
(* earliest of those; a waiting job that is cancelled leaves the wait. A   *)
(* cancelled job that had started keeps its slot until its worker is done, *)
(* so to this model it is still started. The last free slot is kept for an *)
(* AI that has none started: no AI alone holds every slot, and an AI's     *)
(* first job waits only while every slot is taken.                         *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Ais, MaxJobs, Slots, Fault

ASSUME Fault \in {"none", "over_slots", "lost_slot", "in_order_only", "none_kept"}

VARIABLES next, ai, st

vars == <<next, ai, st>>

Jobs == 1..MaxJobs
DefaultAi == CHOOSE a \in Ais : TRUE

Started(s) == {j \in Jobs : s[j] = "started"}
Waiting(s) == {j \in Jobs : s[j] = "waiting"}
RunOf(s, a) == Cardinality({j \in Started(s) : ai[j] = a})

TypeOK ==
    /\ next \in 0..MaxJobs
    /\ ai \in [Jobs -> Ais]
    /\ st \in [Jobs -> {"unused", "started", "waiting", "gone"}]

Init ==
    /\ next = 0
    /\ ai = [j \in Jobs |-> DefaultAi]
    /\ st = [j \in Jobs |-> "unused"]

\* Whether a job of AI a may start in state s: the last free slot only when a has none started.
MayStart(s, a) ==
    LET n == Cardinality(Started(s)) IN
    \/ Fault = "over_slots"
    \/ /\ n < Slots
       /\ Fault = "none_kept" \/ Slots = 1 \/ n + 1 < Slots \/ RunOf(s, a) = 0

Submit(a) ==
    /\ next < MaxJobs
    /\ next' = next + 1
    /\ ai' = [ai EXCEPT ![next + 1] = a]
    /\ st' = [st EXCEPT ![next + 1] =
                IF MayStart(st, a) THEN "started" ELSE "waiting"]

\* Whether waiting job j is the one to start in state s.
First(s, j) ==
    \A k \in Waiting(s) :
        IF Fault = "in_order_only" THEN j <= k
        ELSE \/ RunOf(s, ai[j]) < RunOf(s, ai[k])
             \/ RunOf(s, ai[j]) = RunOf(s, ai[k]) /\ j <= k

Finish(j) ==
    /\ st[j] = "started"
    /\ LET s == [st EXCEPT ![j] = "gone"] IN
       IF Waiting(s) = {} \/ Fault = "lost_slot"
       THEN st' = s
       ELSE LET n == CHOOSE k \in Waiting(s) : First(s, k) IN
            st' = IF MayStart(s, ai[n]) THEN [s EXCEPT ![n] = "started"] ELSE s
    /\ UNCHANGED <<next, ai>>

Drop(j) ==
    /\ st[j] = "waiting"
    /\ st' = [st EXCEPT ![j] = "gone"]
    /\ UNCHANGED <<next, ai>>

Next ==
    \/ \E a \in Ais : Submit(a)
    \/ \E j \in Jobs : Finish(j) \/ Drop(j)

Spec == Init /\ [][Next]_vars

\* The descriptors these jobs hold never pass the slots.
WithinSlots == Cardinality(Started(st)) <= Slots

\* A job waits only while every slot is taken, or every one but the slot kept; the first of an AI, only while every
\* one is.
WaitsOnlyWhenFull ==
    \A j \in Waiting(st) :
        \/ Cardinality(Started(st)) = Slots
        \/ RunOf(st, ai[j]) > 0 /\ Slots > 1 /\ Cardinality(Started(st)) = Slots - 1

\* However many calls one AI makes, a slot is left that it does not hold.
NoAiHoldsAll == Slots > 1 => \A a \in Ais : RunOf(st, a) < Slots

\* The job that starts out of the wait is of an AI with the fewest running, and is the first of its AI.
Kept == {j \in Jobs : st[j] = "started" /\ st'[j] = "started"}
KeptOf(a) == Cardinality({j \in Kept : ai[j] = a})
TakesTurns ==
    [][\A j \in Jobs : (st[j] = "waiting" /\ st'[j] = "started") =>
          \A k \in Jobs : (st[k] = "waiting" /\ st'[k] = "waiting") =>
              /\ KeptOf(ai[j]) <= KeptOf(ai[k])
              /\ ai[k] = ai[j] => j < k]_vars
=============================================================================
