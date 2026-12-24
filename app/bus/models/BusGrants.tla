------------------------------ MODULE BusGrants ------------------------------
(***************************************************************************)
(* Whether a delivery's sender is an AI, from the registry's bus roster   *)
(* (app/bus/bus_grants.h, roadmap row 6.1 t-sp-bridge part 3c; v1.0.80    *)
(* src/server/bus_grants.cpp and its trace models/BusPeerFilter.tla).     *)
(*                                                                         *)
(* One inbox, one sender whose membership of the registry flips while we  *)
(* watch (reg). The code starts a roster query when none runs (Start);    *)
(* the query reads the registry at some moment while it runs (Read) and   *)
(* ends with that roster (Answer) or fails (Fail; a failed start is       *)
(* StartRefused). The outside bus offers a delivery (Offer) and the code   *)
(* is asked again and again what its sender is (Decide).                  *)
(*                                                                         *)
(* The code: a delivery is recorded only while the inbox has an address   *)
(* (a roster read whole and the last query did not fail: Gate), with the  *)
(* query number it waits for, required = started + 1: the first query    *)
(* STARTED after it. It is decided only once a query that far along has   *)
(* answered and none failed since; until then it is pending ("wait").     *)
(*                                                                         *)
(* Sound: a decision says what the registry said at some moment since the *)
(* delivery was offered (seen: every membership the registry had since).  *)
(*                                                                         *)
(* Mode "ok" is the code. The reversed witnesses, each refused:           *)
(*   stale  required = started: the query in flight when the delivery     *)
(*          came, which may have read the registry before it, decides it  *)
(*   known  a pending delivery whose sender the last roster named is      *)
(*          taken as an AI                                                 *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxQueries, MaxOffers, MaxFlips, Mode

Modes == {"ok", "stale", "known"}
ASSUME Mode \in Modes

VARIABLES reg,        \* the sender is enabled in the registry now (the environment)
          flips,      \* how often reg changed (bounded)
          inflight,   \* a query runs
          read,       \* the running query has read the registry
          snap,       \* what it read
          started,    \* queries started (each one's number)
          completed,  \* the number of the last query that answered with a roster
          hasRoster,  \* a roster was read whole
          rosterHas,  \* the last roster lists the sender
          problem,    \* the last query, or its start, failed
          active,     \* the delivery the outside bus offers now (0: none yet)
          dId,        \* the delivery the code has recorded (0: none)
          dRequired,  \* the query number it waits for
          decision,   \* the code's last answer for the active delivery
          seen        \* every membership the registry had since active was offered

vars == <<reg, flips, inflight, read, snap, started, completed, hasRoster, rosterHas, problem, active, dId, dRequired,
          decision, seen>>

Decisions == {"none", "wait", "ai", "other"}

TypeOK ==
    /\ reg \in BOOLEAN /\ flips \in Nat /\ inflight \in BOOLEAN /\ read \in BOOLEAN /\ snap \in BOOLEAN
    /\ started \in Nat /\ completed \in Nat /\ completed <= started
    /\ hasRoster \in BOOLEAN /\ rosterHas \in BOOLEAN /\ problem \in BOOLEAN
    /\ active \in Nat /\ dId \in Nat /\ dId <= active /\ dRequired \in Nat
    /\ decision \in Decisions /\ seen \subseteq BOOLEAN

Init ==
    /\ reg \in BOOLEAN /\ flips = 0
    /\ inflight = FALSE /\ read = FALSE /\ snap = FALSE
    /\ started = 0 /\ completed = 0
    /\ hasRoster = FALSE /\ rosterHas = FALSE /\ problem = FALSE
    /\ active = 0 /\ dId = 0 /\ dRequired = 0 /\ decision = "none" /\ seen = {}

\* The inbox has an address: a roster read whole, the last query did not fail (the inbox is always on the roster).
Gate == hasRoster /\ ~problem

Required(s) == IF Mode = "stale" THEN s ELSE s + 1

Flip ==
    /\ flips < MaxFlips
    /\ reg' = ~reg
    /\ flips' = flips + 1
    /\ seen' = IF active = 0 THEN seen ELSE seen \cup {reg'}
    /\ UNCHANGED <<inflight, read, snap, started, completed, hasRoster, rosterHas, problem, active, dId, dRequired,
                   decision>>

Start ==
    /\ ~inflight
    /\ started < MaxQueries
    /\ inflight' = TRUE /\ read' = FALSE /\ snap' = FALSE
    /\ started' = started + 1
    /\ UNCHANGED <<reg, flips, completed, hasRoster, rosterHas, problem, active, dId, dRequired, decision, seen>>

StartRefused ==
    /\ ~inflight
    /\ problem' = TRUE
    /\ UNCHANGED <<reg, flips, inflight, read, snap, started, completed, hasRoster, rosterHas, active, dId, dRequired,
                   decision, seen>>

Read ==
    /\ inflight /\ ~read
    /\ read' = TRUE /\ snap' = reg
    /\ UNCHANGED <<reg, flips, inflight, started, completed, hasRoster, rosterHas, problem, active, dId, dRequired,
                   decision, seen>>

Answer ==
    /\ inflight /\ read
    /\ inflight' = FALSE /\ read' = FALSE /\ snap' = FALSE
    /\ hasRoster' = TRUE /\ rosterHas' = snap /\ completed' = started /\ problem' = FALSE
    /\ UNCHANGED <<reg, flips, started, active, dId, dRequired, decision, seen>>

Fail ==
    /\ inflight
    /\ inflight' = FALSE /\ read' = FALSE /\ snap' = FALSE
    /\ problem' = TRUE
    /\ UNCHANGED <<reg, flips, started, completed, hasRoster, rosterHas, active, dId, dRequired, decision, seen>>

\* The code records a delivery only through an inbox with an address, and keeps the one it holds for the same id.
Record(n) ==
    IF Gate /\ dId # n THEN dId' = n /\ dRequired' = Required(started) ELSE UNCHANGED <<dId, dRequired>>

Offer ==
    /\ active < MaxOffers
    /\ active' = active + 1
    /\ seen' = {reg}
    /\ decision' = "none"
    /\ Record(active + 1)
    /\ UNCHANGED <<reg, flips, inflight, read, snap, started, completed, hasRoster, rosterHas, problem>>

Honest == IF Gate /\ completed >= dRequired' THEN (IF rosterHas THEN "ai" ELSE "other") ELSE "wait"

Decide ==
    /\ active > 0
    /\ Record(active)
    /\ decision' = IF Mode = "known" /\ Honest = "wait" /\ hasRoster /\ rosterHas THEN "ai" ELSE Honest
    /\ UNCHANGED <<reg, flips, inflight, read, snap, started, completed, hasRoster, rosterHas, problem, active, seen>>

Next == Flip \/ Start \/ StartRefused \/ Read \/ Answer \/ Fail \/ Offer \/ Decide

Spec == Init /\ [][Next]_vars

\* A decision says what the registry said at some moment since the delivery was offered.
Sound == decision \in {"ai", "other"} => (decision = "ai") \in seen
=============================================================================
