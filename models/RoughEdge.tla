------------------------------ MODULE RoughEdge ------------------------------
(***************************************************************************)
(* A rough edge an AI reports (nexus_rough_edge; src/server/house.h,       *)
(* docs/house.md): reported, fixed in a build, told. The server running a  *)
(* build (running) takes an AI's report of an edge: on disk (disk) before  *)
(* the receipt (receipts). A build lists the edges its source says are     *)
(* fixed (Lists, docs/rough-edges-fixed.txt in the build's source). While  *)
(* a server runs a build that lists an edge, each AI that reported it is   *)
(* owed one tell: the hub delivers it once by its id (delivered, tells),   *)
(* and the house then records it (recorded) so that it is not owed again.  *)
(* A server may end at any step (Crash: what is not durable goes) and a    *)
(* build start in its place (Start), a bounded number of times.            *)
(*                                                                         *)
(*   Report(a, e)    the AI's report, written and fsynced, then receipted  *)
(*   Deliver(a, e)   a pass hands the hub the tell; the hub takes it once  *)
(*   Record(a, e)    the house records the tell the hub took               *)
(*   Crash, Start(b) the server ends; a server of build b starts           *)
(*                                                                         *)
(* NeverLost: every receipt's report is on disk (pend: written, not yet   *)
(* durable; always empty here, a witness's).                               *)
(* ToldOnlyIfFixed: every tell was given by a server running a build that  *)
(* lists the edge.                                                         *)
(* TellOnce: an AI is told of an edge at most once.                        *)
(* Told: an AI that reported an edge listed by the running build is told,  *)
(* unless the server stops running that build.                             *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS AIs, Edges, Builds, FixedB, FixedE, MaxStarts

\* The edges each build's source lists as fixed: one build, one edge.
Lists(b) == IF b = FixedB THEN {FixedE} ELSE {}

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
    /\ disk' = disk \cup {<<a, e>>} /\ receipts' = receipts \cup {<<a, e>>}
    /\ UNCHANGED <<running, starts, pend, delivered, tells, recorded>>

\* House::pass owes a tell for an edge the running build lists, to an AI that reported it and is not recorded as told;
\* the hub keeps it once by its id (sync::Hub::receiveBus), so a tell owed again after a crash is taken, not repeated.
Deliver(a, e) ==
    /\ running /= "down" /\ e \in Lists(running)
    /\ <<a, e>> \in disk /\ <<a, e>> \notin recorded /\ delivered[<<a, e>>] = 0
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
