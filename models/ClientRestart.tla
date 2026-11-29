---------------------------- MODULE ClientRestart ----------------------------
(***************************************************************************)
(* /restart: the window quits and starts itself again (src/client_restart *)
(* .h). The old window saves what a quit would lose, starts the new one,  *)
(* lets go of the client home's lock, and ends only once the new one has  *)
(* said it is up; if the new one fails, the old one stops it, waits for   *)
(* it to end, and takes the lock back. nexus::ClientRestart is the old    *)
(* window's side; the new window (main.cpp) and the OS are its            *)
(* environment.                                                           *)
(*                                                                         *)
(*   old    "idle" (running, no restart or one that failed), "spawned"    *)
(*          (the new window started, the lock still held), "waiting"      *)
(*          (the lock let go, waiting for "R"), "stopping" (the new       *)
(*          window failed and is being stopped) or "gone" (it ended)      *)
(*   new    "none", "locking" (started, waiting for the lock), "up" (it   *)
(*          holds the lock and opens its window), "ready" (it said "R"),  *)
(*          or "dead" (it ended, crashed or was killed, before it was     *)
(*          ready)                                                        *)
(*   lock   who holds the client home's lock: "old", "new" or "free"      *)
(*   said   the new window's "R" is in the socket                         *)
(*                                                                         *)
(* The new window may hang or end at any moment before it is ready: no    *)
(* fairness for it. The old window's steps are weakly fair, its deadline  *)
(* among them. A window that is up is any window: its later life is no    *)
(* part of this model.                                                    *)
(***************************************************************************)
EXTENDS Naturals, TLC

VARIABLES old, new, lock, said

vars == <<old, new, lock, said>>

TypeOK ==
    /\ old \in {"idle", "spawned", "waiting", "stopping", "gone"}
    /\ new \in {"none", "locking", "up", "ready", "dead"}
    /\ lock \in {"old", "new", "free"}
    /\ said \in BOOLEAN

Init ==
    /\ old = "idle"
    /\ new = "none"
    /\ lock = "old"
    /\ said = FALSE

\* /restart: the state is saved and the writer holds; the new window starts (a failed spawn changes nothing here: the
\* old window takes back what it saved and stays idle, which is a stutter).
Spawn ==
    /\ old = "idle"
    /\ new \in {"none", "dead"}
    /\ old' = "spawned"
    /\ new' = "locking"
    /\ said' = FALSE
    /\ UNCHANGED lock

\* The old window lets go of the hotkey and the lock.
Release ==
    /\ old = "spawned"
    /\ old' = "waiting"
    /\ lock' = "free"
    /\ UNCHANGED <<new, said>>

\* The new window takes the lock it was waiting for.
NewLocks ==
    /\ new = "locking"
    /\ lock = "free"
    /\ new' = "up"
    /\ lock' = "new"
    /\ UNCHANGED <<old, said>>

\* It has read restart.txt and opened its window: "R".
NewReady ==
    /\ new = "up"
    /\ new' = "ready"
    /\ said' = TRUE
    /\ UNCHANGED <<old, lock>>

\* It ends before it is ready (it could not open, timed out on the lock, crashed): the OS lets its lock go.
NewDies ==
    /\ new \in {"locking", "up"}
    /\ new' = "dead"
    /\ lock' = IF lock = "new" THEN "free" ELSE lock
    /\ UNCHANGED <<old, said>>

\* "R": the old window ends.
OldExits ==
    /\ old = "waiting"
    /\ said
    /\ old' = "gone"
    /\ UNCHANGED <<new, lock, said>>

\* The new window's socket closed without "R", or the deadline passed: the old window asks it to stop.
OldFails ==
    /\ old = "waiting"
    /\ ~said
    /\ old' = "stopping"
    /\ UNCHANGED <<new, lock, said>>

\* The stop, then the kill after kRestartStopSeconds: the new window ends, whatever it was doing (even an "R" that came
\* too late is not followed).
OldKills ==
    /\ old = "stopping"
    /\ new \in {"locking", "up", "ready"}
    /\ new' = "dead"
    /\ lock' = IF lock = "new" THEN "free" ELSE lock
    /\ UNCHANGED <<old, said>>

\* The new window has ended (and been waited for): the old one takes the lock back and carries on.
OldReclaims ==
    /\ old = "stopping"
    /\ new = "dead"
    /\ lock = "free"
    /\ old' = "idle"
    /\ lock' = "old"
    /\ said' = FALSE
    /\ UNCHANGED new

OldNext == Spawn \/ Release \/ OldExits \/ OldFails \/ OldKills \/ OldReclaims
NewNext == NewLocks \/ NewReady \/ NewDies

\* The restart is over and the new window is the window: nothing more happens here.
Done == old = "gone" /\ UNCHANGED vars

Next == OldNext \/ NewNext \/ Done

\* The old window's steps but Spawn (a person's /restart, never forced) are fair; the new window's are not.
Fairness ==
    /\ WF_vars(Release)
    /\ WF_vars(OldExits)
    /\ WF_vars(OldFails)
    /\ WF_vars(OldKills)
    /\ WF_vars(OldReclaims)

Spec == Init /\ [][Next]_vars /\ Fairness

---------------------------------------------------------------------------
\* Properties.

\* There is always a window: the old one until the new one has said it is up.
AlwaysAWindow == old = "gone" => new = "ready"

\* Who writes the client home: the old window only while it runs with no restart under way (its writer holds
\* meanwhile), the new one once it holds the lock. Never both, and never without the lock.
OldWrites == old = "idle"
NewWrites == new \in {"up", "ready"}
OneWriter ==
    /\ ~(OldWrites /\ NewWrites)
    /\ OldWrites => lock = "old"
    /\ NewWrites => lock = "new"

\* The old window takes the lock back only from a new window that has ended.
ReclaimAfterEnd == old = "idle" /\ new # "none" => new = "dead"

\* A restart is over in the end: the old window has ended for a ready new one, or carries on.
RestartEnds == old \in {"spawned", "waiting", "stopping"} ~> old \in {"idle", "gone"}

=============================================================================
