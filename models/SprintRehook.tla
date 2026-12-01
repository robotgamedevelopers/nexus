----------------------------- MODULE SprintRehook -----------------------------
(***************************************************************************)
(* Which rows the sprint helper hooks in again for a Nexus AI              *)
(* (tools/sprint/main.go call, tools/sprint/hooks.go; docs/driver-         *)
(* protocol.md, nexus_sprint). One AI, its own row in nova-sprint, and the  *)
(* helper's record of the role the AI hooked in with through this server.  *)
(*                                                                         *)
(*   sprint   the row's hook as nova-sprint holds it: none, or a role      *)
(*   fresh    whether that hook is on the AI's bus hook of now; the server *)
(*            starts the bus hook again on a restart or handover, and then *)
(*            nova-sprint refuses the row's verbs with "hook in first"     *)
(*   record   the helper's record (sprint-hooks/<ai>): a role or none      *)
(*   own      the role the AI itself chose through this server, and has    *)
(*            not left since: what the record is meant to hold             *)
(*   last     the last event: its kind, nova-sprint's answer, the role     *)
(*            that answer named, and whether the helper ran a hook (ran)   *)
(*                                                                         *)
(*   Hook(r)      the AI's hook: taken, already hooked in that role, or    *)
(*                refused (another role, not on the bus)                   *)
(*   Unhook       the AI's unhook of its own row, taken or refused         *)
(*   Up           up or restore, which hook the AI in as coordinator       *)
(*   Call(k)      a verb of kind k: a read, a worker's act, or a           *)
(*                coordinator's act; nova-sprint answers ok, "hook in      *)
(*                first" naming the row's role once its bus hook started   *)
(*                again, and for a row with no hook "not hooked in"        *)
(*                (nova-sprint #865 on) or, from a nova-sprint before it,  *)
(*                "hook in first" naming any role; the helper may run the  *)
(*                hook named and the verb again                            *)
(*   BusRestart   the server starts the AI's bus hook again                *)
(*   Elsewhere(r) the row hooked in by another way (another server, the    *)
(*                command line); Removed: unhooked or retired by the       *)
(*                coordinator                                              *)
(*                                                                         *)
(* RehookOnlyOwn: the helper runs a hook only in the role the AI chose     *)
(* through this server and has not left (the dogfood of 2026-11-30: an AI  *)
(* that never hooked in called policy show and was hooked in as a worker). *)
(* ReadNeverHooks: never for a read. NoWorkerForCoordinatorVerb: never a   *)
(* worker's hook for a coordinator's verb. RehooksItsOwn: a verb that acts *)
(* of an AI whose own hook was cut by a bus restart is hooked in again.    *)
(* RecordIsOwn: the record is the AI's own choice.                         *)
(***************************************************************************)
EXTENDS Naturals

CONSTANT MaxSteps

Roles == {"worker", "coordinator"}
Hooked == Roles \cup {"none"}
Kinds == {"read", "act", "coord"}
Said == {"ok", "first", "not", "already", "other"}
Last == [kind : Kinds \cup {"hook", "unhook", "up", "env", "start"}, said : Said, role : Hooked, ran : BOOLEAN]

VARIABLES sprint, fresh, record, own, last, n

vars == <<sprint, fresh, record, own, last, n>>

TypeOK ==
    /\ sprint \in Hooked /\ fresh \in BOOLEAN /\ record \in Hooked /\ own \in Hooked
    /\ last \in Last /\ n \in 0..MaxSteps

Init ==
    /\ sprint = "none" /\ fresh = TRUE /\ record = "none" /\ own = "none"
    /\ last = [kind |-> "start", said |-> "ok", role |-> "none", ran |-> FALSE]
    /\ n = 0

Step == n < MaxSteps /\ n' = n + 1

Ev(kind, said, role, ran) == last' = [kind |-> kind, said |-> said, role |-> role, ran |-> ran]

Hook(r) ==
    /\ Step
    /\ \/ /\ sprint = "none" \/ (sprint = r /\ ~fresh)
          /\ sprint' = r /\ fresh' = TRUE /\ record' = r /\ own' = r
          /\ Ev("hook", "ok", r, FALSE)
       \/ /\ sprint = r /\ fresh
          /\ record' = r /\ own' = r /\ UNCHANGED <<sprint, fresh>>
          /\ Ev("hook", "already", r, FALSE)
       \/ /\ UNCHANGED <<sprint, fresh, record, own>>
          /\ Ev("hook", "other", r, FALSE)

\* The record goes with the AI's own unhook, taken or refused: the AI has left whatever nova-sprint said.
Unhook ==
    /\ Step
    /\ record' = "none" /\ own' = "none" /\ UNCHANGED fresh
    /\ \/ sprint' = "none" /\ Ev("unhook", "ok", "none", FALSE)
       \/ UNCHANGED sprint /\ Ev("unhook", "other", "none", FALSE)

Up ==
    /\ Step
    /\ \/ /\ sprint' = "coordinator" /\ fresh' = TRUE /\ record' = "coordinator" /\ own' = "coordinator"
          /\ Ev("up", "ok", "coordinator", FALSE)
       \/ /\ UNCHANGED <<sprint, fresh, record, own>>
          /\ Ev("up", "other", "none", FALSE)

\* What nova-sprint answers a verb of the row.
Answers ==
    IF sprint = "none"
    THEN {[said |-> "not", role |-> "none"]} \cup {[said |-> "first", role |-> r] : r \in Roles}
    ELSE IF ~fresh THEN {[said |-> "first", role |-> sprint]}
    ELSE {[said |-> "ok", role |-> "none"]}

\* The helper's choice: hook in again only after "hook in first", for a verb that acts, in the role recorded, and a
\* worker only for a worker's verb.
Rehooks(k, a) ==
    /\ a.said = "first" /\ k # "read" /\ record = a.role
    /\ ~(a.role = "worker" /\ k = "coord")

Call(k) ==
    /\ Step
    /\ \E a \in Answers :
        IF Rehooks(k, a)
        THEN /\ Ev(k, a.said, a.role, TRUE)
             /\ \/ sprint' = a.role /\ fresh' = TRUE
                \/ UNCHANGED <<sprint, fresh>>
        ELSE Ev(k, a.said, a.role, FALSE) /\ UNCHANGED <<sprint, fresh>>
    /\ UNCHANGED <<record, own>>

BusRestart ==
    /\ Step /\ fresh /\ fresh' = FALSE
    /\ Ev("env", "ok", "none", FALSE)
    /\ UNCHANGED <<sprint, record, own>>

Elsewhere(r) ==
    /\ Step /\ sprint' = r /\ fresh' = TRUE
    /\ Ev("env", "ok", r, FALSE)
    /\ UNCHANGED <<record, own>>

Removed ==
    /\ Step /\ sprint # "none" /\ sprint' = "none"
    /\ Ev("env", "ok", "none", FALSE)
    /\ UNCHANGED <<fresh, record, own>>

Next ==
    \/ \E r \in Roles : Hook(r) \/ Elsewhere(r)
    \/ Unhook \/ Up \/ BusRestart \/ Removed
    \/ \E k \in Kinds : Call(k)

Spec == Init /\ [][Next]_vars

RehookOnlyOwn == last.ran => own # "none" /\ own = last.role

ReadNeverHooks == last.ran => last.kind \in {"act", "coord"}

NoWorkerForCoordinatorVerb == last.ran /\ last.role = "worker" => last.kind = "act"

RehooksItsOwn ==
    (/\ last.kind \in {"act", "coord"} /\ last.said = "first"
     /\ own # "none" /\ last.role = own
     /\ ~(own = "worker" /\ last.kind = "coord")) => last.ran

RecordIsOwn == record = own
=============================================================================
