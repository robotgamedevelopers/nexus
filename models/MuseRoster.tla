----------------------------- MODULE MuseRoster -----------------------------
\* A Muse AI's sub-agent roster across the restarts of the Muse host it runs in, the root execution slots Muse holds
\* for it, and what the rpc driver does at each host's start (drivers/rpc/nexus_rpc/backends.py: muse_sweep,
\* muse_recovered, muse_close; muse calls muse_sweep before any turn).
\*
\* Muse 1.4.25 (muse serve, the harness of a Muse AI) runs every sub-agent of a session inside its own process, and
\* keeps the session's roster on disk: one row per child, which a later host reads back on session/resume. Muse
\* refuses a spawn with root_capacity_exhausted while the root's pool (agents.execution_capacity) is full, and the pool
\* is held by every row whose control status is not resultReady or closed (Held). A host that stops ends every child
\* it ran, but the rows stay: a row still accepted, starting or running until Muse's recovery scan, which runs after
\* session/resume has answered, marks it recoveryPending (Fold), and a row that was never bound to a child session
\* (a deferred spawn) the scan passes over and leaves accepted for good. A recoveryPending row is resolved only when
\* something waits on it. So, before this model, every restart left the pool full of children no runtime runs:
\* Aurora's session of 2026-11-30, hosts stopped at 15:25 and 15:54, spawns refused all evening (WNoSweep).
\*
\* The driver now closes, at each host's start and before any turn, every row the roster lists that has not ended
\* (SweepClose: subagent/list, then subagent/close for each), and closes at once any row Muse later reports
\* recoveryPending (NoticeClose: a row its scan folded after the list was read).
\*
\* roster is Muse's control status of each child, abstracted: "none" (not spawned), "live" (accepted, starting,
\* running or closing), "ready" (resultReady), "pending" (recoveryPending), "closed". bound is the children Muse bound
\* to a child session, which its recovery scan folds. alive is the children whose runtime runs in the current host,
\* host whether that host runs, phase the driver's (down, sweep: the host has started and the driver has not finished
\* closing, ready: turns may run), listed the rows the driver read from subagent/list and has not closed yet, and
\* restarts the host starts so far (bounds the state space).
\*
\* Bound to the code by drivers/rpc/muse_roster_walk.py (MuseRosterTrace.tla).
EXTENDS Naturals, FiniteSets

CONSTANTS Kids, Cap, MaxRestarts

VARIABLES roster, bound, alive, host, phase, listed, restarts

vars == <<roster, bound, alive, host, phase, listed, restarts>>

Statuses == {"none", "live", "ready", "pending", "closed"}

\* The rows that hold one of the root's slots: Muse's accounting.
Held == {k \in Kids : roster[k] \in {"live", "pending"}}

\* The rows the driver closes at a host's start: every one spawned that has not ended.
Open == {k \in Kids : roster[k] \notin {"none", "ready", "closed"}}

Init ==
    /\ roster = [k \in Kids |-> "none"] /\ bound = {} /\ alive = {}
    /\ host = TRUE /\ phase = "ready" /\ listed = {} /\ restarts = 0

\* The AI spawns k (subagent_spawn) and Muse admits it, bound to a child session or deferred.
Spawn(k, b) ==
    /\ host /\ phase = "ready" /\ roster[k] = "none" /\ Cardinality(Held) < Cap
    /\ roster' = [roster EXCEPT ![k] = "live"]
    /\ bound' = IF b THEN bound \cup {k} ELSE bound
    /\ alive' = alive \cup {k}
    /\ UNCHANGED <<host, phase, listed, restarts>>

\* Muse refuses a spawn: root_capacity_exhausted. Nothing changes.
Reject ==
    /\ host /\ phase = "ready" /\ Cardinality(Held) >= Cap
    /\ UNCHANGED vars

\* k's work ends with its result ready.
Finish(k) ==
    /\ k \in alive /\ roster[k] = "live"
    /\ roster' = [roster EXCEPT ![k] = "ready"]
    /\ alive' = alive \ {k}
    /\ UNCHANGED <<bound, host, phase, listed, restarts>>

\* The AI cancels or closes k while its runtime runs.
Cancel(k) ==
    /\ k \in alive /\ roster[k] = "live"
    /\ roster' = [roster EXCEPT ![k] = "closed"]
    /\ alive' = alive \ {k}
    /\ UNCHANGED <<bound, host, phase, listed, restarts>>

\* The host stops (Nexus restarts, the driver is ended or reaps it): every child's runtime ends with it; the roster
\* stays as it was.
Crash ==
    /\ host
    /\ host' = FALSE /\ alive' = {} /\ phase' = "down" /\ listed' = {}
    /\ UNCHANGED <<roster, bound, restarts>>

\* A new host starts on the session, and the driver reads the roster (subagent/list): it will close the rows in L.
StartListing(L) ==
    /\ ~host /\ restarts < MaxRestarts
    /\ host' = TRUE /\ restarts' = restarts + 1
    /\ phase' = "sweep" /\ listed' = L
    /\ UNCHANGED <<roster, bound, alive>>

Start == StartListing(Open)

\* Muse's recovery scan marks a bound row whose runtime is gone recoveryPending.
Fold(k) ==
    /\ host /\ roster[k] = "live" /\ k \in bound /\ k \notin alive
    /\ roster' = [roster EXCEPT ![k] = "pending"]
    /\ UNCHANGED <<bound, alive, host, phase, listed, restarts>>

\* The driver closes a row it listed (subagent/close).
SweepClose(k) ==
    /\ host /\ phase = "sweep" /\ k \in listed
    /\ roster' = [roster EXCEPT ![k] = "closed"]
    /\ listed' = listed \ {k}
    /\ UNCHANGED <<bound, alive, host, phase, restarts>>

\* The driver has closed every row it listed: turns may run.
SweepDone ==
    /\ host /\ phase = "sweep" /\ listed = {}
    /\ phase' = "ready"
    /\ UNCHANGED <<roster, bound, alive, host, listed, restarts>>

\* Muse reports a row recoveryPending, and the driver closes it (muse_recovered).
NoticeClose(k) ==
    /\ host /\ roster[k] = "pending"
    /\ roster' = [roster EXCEPT ![k] = "closed"]
    /\ UNCHANGED <<bound, alive, host, phase, listed, restarts>>

Harness ==
    \/ \E k \in Kids, b \in BOOLEAN : Spawn(k, b)
    \/ Reject
    \/ \E k \in Kids : Finish(k) \/ Cancel(k) \/ Fold(k)
    \/ Crash

Driver == \E k \in Kids : SweepClose(k) \/ NoticeClose(k)

Next == Harness \/ Start \/ Driver \/ SweepDone

Fairness == WF_vars(SweepDone) /\ \A k \in Kids : WF_vars(SweepClose(k)) /\ WF_vars(NoticeClose(k))

Spec == Init /\ [][Next]_vars /\ Fairness

SafeSpec == Init /\ [][Next]_vars

\* Reversed witness: the driver before this model, which read no roster at a host's start and closed nothing.
NoSweepStart ==
    /\ ~host /\ restarts < MaxRestarts
    /\ host' = TRUE /\ restarts' = restarts + 1 /\ phase' = "ready"
    /\ UNCHANGED <<roster, bound, alive, listed>>
NoSweepSpec == Init /\ [][Harness \/ NoSweepStart]_vars

\* Reversed witness: a driver that closes only the rows the roster already shows recoveryPending: a row Muse's scan has
\* not folded yet, or one it never folds (a deferred spawn), stays and holds its slot.
PendingOnlyStart == StartListing({k \in Kids : roster[k] = "pending"})
PendingOnlySpec == Init /\ [][Harness \/ PendingOnlyStart \/ Driver \/ SweepDone]_vars

TypeOK ==
    /\ roster \in [Kids -> Statuses] /\ bound \subseteq Kids /\ alive \subseteq Kids
    /\ host \in BOOLEAN /\ phase \in {"down", "sweep", "ready"} /\ listed \subseteq Kids
    /\ restarts \in 0..MaxRestarts

\* Once turns may run, the slots Muse holds are exactly the live children: no slot is held by a child no runtime runs.
SlotsAreLive == (host /\ phase = "ready") => Held = alive

\* A child the roster shows as not ended (status lists it running, accepted or awaiting recovery) is one a send or a
\* cancel can reach: its runtime runs. Otherwise the roster shows it ended.
StatusResolves == (host /\ phase = "ready") => \A k \in Kids : roster[k] \in {"live", "pending"} => k \in alive

\* A child's runtime runs only on the host that is up, and only for a row that is live.
AliveIsLive == \A k \in alive : host /\ roster[k] = "live"

CapacityKept == Cardinality(alive) <= Cap

\* After a host's start the driver finishes closing, and turns run (unless the host stops first).
SweepEnds == (host /\ phase = "sweep") ~> (phase = "ready" \/ ~host)
=============================================================================
