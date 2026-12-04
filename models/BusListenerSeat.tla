-------------------------- MODULE BusListenerSeat --------------------------
(***************************************************************************)
(* One bus listener per AI (AGENTS.md "Sessions";                          *)
(* src/server/bus_listener_seat.h, Drivers::spawnArgv and                  *)
(* Drivers::followListener).                                               *)
(*                                                                         *)
(* An AI whose Claude driver holds its message bus listener (the           *)
(* registry's startup.bus_listener with no bus_owner: the driver's         *)
(* --bus-listener) may have several sessions open, each with its own      *)
(* driver. Exactly one of them holds the listener: the continuing          *)
(* session, the AI's first open session on its default instance (the      *)
(* lowest id), the one Hub::deliverBus delivers to. A driver holds it when *)
(* it was started holding it, and only the continuing session's start     *)
(* holds it, and only while no other driver of the AI holds it. When the   *)
(* continuing session closes, the next becomes continuing: its driver,     *)
(* started without the listener, is ended quietly once idle (no turn, no   *)
(* work held), so that its next start holds it.                            *)
(*                                                                         *)
(* The environment: the server makes sessions with the next id (a          *)
(* create; never a lower id than one made before), closes an idle one     *)
(* (its driver ended with it), a driver starts, a turn opens and ends, and *)
(* a driver exits on its own (a crash, a retire for another reason).       *)
(*                                                                         *)
(* Not modelled: a session moved onto the default instance, which can make *)
(* a lower id the continuing one while the holder works (the same rule     *)
(* ends the old holder once idle, and the new continuing session waits for *)
(* that; unit-tested, bus_listener_seat_unit); the driver's process end     *)
(* after a close, which the code counts as running until it is collected   *)
(* (more conservative than this model's).                                  *)
(*                                                                         *)
(* Bug, for the reversed witnesses: "none"; "per-session", every start     *)
(* holds a listener (the server before 2026-12-04); "lost", the continuing *)
(* session's driver started without it is never ended, so the listener is  *)
(* lost when the session that held it closes.                              *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS MaxId, Bug

ASSUME MaxId >= 2 /\ Bug \in {"none", "per-session", "lost"}

VARIABLES
    open,       \* the ids of the AI's open sessions
    nextId,     \* the next id the server mints
    drv,        \* each id's driver: "none", "plain" (running, no listener) or "holding" (running, the listener)
    busy        \* each id's driver has a turn open or holds work

vars == <<open, nextId, drv, busy>>

Ids == 1 .. MaxId
Min(S) == CHOOSE i \in S : \A k \in S : i <= k

\* The continuing session: the AI's first open session (0 when none is open).
Cont == IF open = {} THEN 0 ELSE Min(open)

Holders == {s \in Ids : drv[s] = "holding"}

\* A driver starting now for s holds the listener (bus_listener_seat.h takesListener).
Takes(s) == Bug = "per-session" \/ (s = Cont /\ Holders \ {s} = {})

\* Its driver is to be ended once idle so that the listener follows (listenerRetires): it holds the listener in a
\* session that is not continuing, or it is the continuing session's, started without it, while no driver holds it.
Mismatch(s) ==
    \/ drv[s] = "holding" /\ s # Cont
    \/ Bug # "lost" /\ drv[s] = "plain" /\ s = Cont /\ Holders = {}

TypeOK ==
    /\ open \subseteq Ids
    /\ nextId \in 1 .. MaxId + 1
    /\ drv \in [Ids -> {"none", "plain", "holding"}]
    /\ busy \in [Ids -> BOOLEAN]

\* The window's ensure at launch: the AI's first session, no driver yet.
Init ==
    /\ open = {1}
    /\ nextId = 2
    /\ drv = [s \in Ids |-> "none"]
    /\ busy = [s \in Ids |-> FALSE]

Make ==
    /\ nextId <= MaxId
    /\ open' = open \cup {nextId}
    /\ nextId' = nextId + 1
    /\ UNCHANGED <<drv, busy>>

Start(s) ==
    /\ s \in open
    /\ drv[s] = "none"
    /\ drv' = [drv EXCEPT ![s] = IF Takes(s) THEN "holding" ELSE "plain"]
    /\ UNCHANGED <<open, nextId, busy>>

Begin(s) ==
    /\ drv[s] # "none"
    /\ ~busy[s]
    /\ busy' = [busy EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<open, nextId, drv>>

Finish(s) ==
    /\ busy[s]
    /\ busy' = [busy EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<open, nextId, drv>>

\* A driver ends on its own: a crash, an exit, a retire for its account or settings.
Exit(s) ==
    /\ drv[s] # "none"
    /\ drv' = [drv EXCEPT ![s] = "none"]
    /\ busy' = [busy EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<open, nextId>>

\* The hub closes no session a turn runs in (Hub::close); its driver is ended with it (Drivers::closed).
Close(s) ==
    /\ s \in open
    /\ ~busy[s]
    /\ open' = open \ {s}
    /\ drv' = [drv EXCEPT ![s] = "none"]
    /\ UNCHANGED <<nextId, busy>>

\* The listener follows (Drivers::followListener): an idle driver whose listener is not where it should be is ended
\* quietly.
Retire(s) ==
    /\ drv[s] # "none"
    /\ ~busy[s]
    /\ Mismatch(s)
    /\ drv' = [drv EXCEPT ![s] = "none"]
    /\ UNCHANGED <<open, nextId, busy>>

\* Every id made and every session closed: nothing left to do (no deadlock).
Done == nextId > MaxId /\ open = {} /\ UNCHANGED vars

Next ==
    \/ Make
    \/ Done
    \/ \E s \in Ids : Start(s) \/ Begin(s) \/ Finish(s) \/ Exit(s) \/ Close(s) \/ Retire(s)

\* A turn ends; the listener's retire, enabled at each idle moment, is taken.
Fairness == \A s \in Ids : WF_vars(Finish(s)) /\ SF_vars(Retire(s))

Spec == Init /\ [][Next]_vars /\ Fairness

\* At most one driver of the AI holds its listener.
AtMostOne == Cardinality(Holders) <= 1

\* The one that holds it is the continuing session's.
OnlyContinuing == \A s \in Holders : s = Cont

\* A driver of the continuing session starts holding the listener, and no other does.
StartsHolding ==
    [][\A s \in Ids : (drv[s] = "none" /\ drv'[s] # "none") => (drv'[s] = "holding" <=> s = Cont)]_vars

\* The listener follows a close: the continuing session's driver started without it is ended (and its next start
\* holds it), unless the session stops being the continuing one or its driver ends first.
Follows == \A s \in Ids : (s = Cont /\ drv[s] = "plain") ~> (s # Cont \/ drv[s] # "plain")
=============================================================================
