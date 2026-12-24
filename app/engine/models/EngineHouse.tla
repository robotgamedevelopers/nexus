---------------------------- MODULE EngineHouse ----------------------------
(***************************************************************************)
(* A rough edge an AI reports (nexus_rough_edge; app/broker/house.h):      *)
(* reported, fixed in a build, told. v1's models/RoughEdge.tla, bound to   *)
(* v2's code: the house (HouseTools, House) keeps the reports, and the     *)
(* engine's pass (app/engine/house_pass.h) sends what it owes on the bus,  *)
(* which takes a message once by its upstream id.                          *)
(*                                                                         *)
(*   Report(a, e)    the AI's report, on disk (disk), then its receipt     *)
(*   Deliver(a, e)   a pass sends the tell; the bus takes it once by id    *)
(*   Record(a, e)    the house records the tell the bus took               *)
(*   Crash, Start(b) the server ends at any step; one of build b starts    *)
(*                                                                         *)
(* NeverLost: every receipt's report is on disk.                           *)
(* ToldOnlyIfFixed: a tell comes from a server running a build that lists  *)
(* the edge as fixed. TellOnce: an AI is told of an edge at most once.     *)
(* Told: an AI that reported an edge the running build lists is told,      *)
(* unless that build stops running.                                        *)
(*                                                                         *)
(* Broken names the reversed witness: "early" (the receipt before the      *)
(* write is durable), "anybuild" (a tell for an edge some other build      *)
(* lists), "twice" (a message with no id to keep it once by), "quiet" (the *)
(* pass sends nothing); "none" is the code.                                *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS AIs, Edges, MaxStarts, Broken

Builds == {"b1", "b2", "b3"}
\* The edges each build's docs/rough-edges-fixed.txt lists.
Lists(b) == CASE b = "b2" -> {"e1"} [] b = "b3" -> {"e1", "e2"} [] OTHER -> {}

VARIABLES running, starts, disk, pend, receipts, delivered, tells, recorded

vars == <<running, starts, disk, pend, receipts, delivered, tells, recorded>>

Pairs == AIs \X Edges

TypeOK ==
    /\ running \in Builds \cup {"down"}
    /\ starts \in 0..MaxStarts
    /\ disk \subseteq Pairs /\ pend \subseteq Pairs /\ receipts \subseteq Pairs
    /\ delivered \in [Pairs -> 0..2]
    /\ tells \subseteq (AIs \X Edges \X Builds)
    /\ recorded \subseteq Pairs

Init ==
    /\ running \in Builds /\ starts = 0
    /\ disk = {} /\ pend = {} /\ receipts = {}
    /\ delivered = [p \in Pairs |-> 0] /\ tells = {} /\ recorded = {}

Report(a, e) ==
    /\ running /= "down"
    /\ IF Broken = "early" THEN pend' = pend \cup {<<a, e>>} /\ UNCHANGED disk
                           ELSE disk' = disk \cup {<<a, e>>} /\ UNCHANGED pend
    /\ receipts' = receipts \cup {<<a, e>>}
    /\ UNCHANGED <<running, starts, delivered, tells, recorded>>

\* "early" only: the write becomes durable, unless a crash came first.
Flush ==
    /\ pend /= {}
    /\ disk' = disk \cup pend /\ pend' = {}
    /\ UNCHANGED <<running, starts, receipts, delivered, tells, recorded>>

Deliver(a, e) ==
    /\ Broken /= "quiet"
    /\ running /= "down"
    /\ e \in IF Broken = "anybuild" THEN UNION {Lists(b) : b \in Builds} ELSE Lists(running)
    /\ <<a, e>> \in disk /\ <<a, e>> \notin recorded
    /\ delivered[<<a, e>>] < IF Broken = "twice" THEN 2 ELSE 1
    /\ delivered' = [delivered EXCEPT ![<<a, e>>] = @ + 1]
    /\ tells' = tells \cup {<<a, e, running>>}
    /\ UNCHANGED <<running, starts, disk, pend, receipts, recorded>>

Record(a, e) ==
    /\ running /= "down" /\ e \in Lists(running)
    /\ delivered[<<a, e>>] >= 1 /\ <<a, e>> \notin recorded
    /\ recorded' = recorded \cup {<<a, e>>}
    /\ UNCHANGED <<running, starts, disk, pend, receipts, delivered, tells>>

Crash ==
    /\ running /= "down" /\ starts < MaxStarts
    /\ running' = "down" /\ pend' = {}
    /\ UNCHANGED <<starts, disk, receipts, delivered, tells, recorded>>

Start(b) ==
    /\ running = "down"
    /\ running' = b /\ starts' = starts + 1
    /\ UNCHANGED <<disk, pend, receipts, delivered, tells, recorded>>

Next ==
    \/ \E a \in AIs, e \in Edges : Report(a, e) \/ Deliver(a, e) \/ Record(a, e)
    \/ Flush
    \/ Crash
    \/ \E b \in Builds : Start(b)

Spec == Init /\ [][Next]_vars
        /\ WF_vars(\E b \in Builds : Start(b))
        /\ \A a \in AIs, e \in Edges : WF_vars(Deliver(a, e)) /\ WF_vars(Record(a, e))

NeverLost == receipts \subseteq disk
ToldOnlyIfFixed == \A t \in tells : t[2] \in Lists(t[3])
TellOnce == \A p \in Pairs : delivered[p] <= 1
Told == \A a \in AIs, e \in Edges :
            (<<a, e>> \in disk /\ running /= "down" /\ e \in Lists(running)) ~>
                (delivered[<<a, e>>] >= 1 \/ running = "down" \/ e \notin Lists(running))
=============================================================================
