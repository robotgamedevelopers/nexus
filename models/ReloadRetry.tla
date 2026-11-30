---------------------------- MODULE ReloadRetry ----------------------------
(***************************************************************************)
(* When the window tries an installed client module (src/client_reload.mm *)
(* with src/client_reload_attempts.h nexus::ReloadAttempts). The installed *)
(* app's marker names a revision; each install is a new marker file. The  *)
(* window tries each install it sees once; a try ends loaded (in use),     *)
(* incompatible (it can never load in this window) or failed (it may load  *)
(* later: the install was still being written, a read or a load failed).  *)
(* A failed one is tried again, up to MaxAttempts tries in all, then left  *)
(* until another install. The window's own revision (0 here) counts as    *)
(* loaded from the start, under any marker.                               *)
(*                                                                         *)
(*   installed  the revision and marker the app's marker file names now   *)
(*   installs   how many installs there have been (each a new marker)      *)
(*   rev, marker  the install the window last tried (marker 0: any)        *)
(*   st         how its try stands                                         *)
(*   attempts   the tries of it so far                                     *)
(*                                                                         *)
(* Time is abstract: a retry's wait is a check that may come at any time   *)
(* after the failure (the code waits 1 s, 2 s, 4 s).                       *)
(***************************************************************************)
EXTENDS Naturals, TLC

CONSTANTS Revisions,    \* the revisions an install may name; 0 is the window's own
          MaxInstalls,  \* the bound on installs, for a finite state space
          MaxAttempts   \* the most tries of one install

VARIABLES installed, installs, rev, marker, st, attempts

vars == <<installed, installs, rev, marker, st, attempts>>

States == {"loaded", "incompatible", "trying", "retrying", "givenup"}
Outcomes == {"loaded", "incompatible", "failed"}

TypeOK ==
    /\ installed \in [rev : Revisions \cup {0}, marker : 0..MaxInstalls]
    /\ installs \in 0..MaxInstalls
    /\ rev \in Revisions \cup {0}
    /\ marker \in 0..MaxInstalls
    /\ st \in States
    /\ attempts \in 0..MaxAttempts

Init ==
    /\ installed = [rev |-> 0, marker |-> 0]
    /\ installs = 0
    /\ rev = 0
    /\ marker = 0
    /\ st = "loaded"
    /\ attempts = 0

\* An install: the app replaced, its marker a new file naming revision r.
Install(r) ==
    /\ installs < MaxInstalls
    /\ installs' = installs + 1
    /\ installed' = [rev |-> r, marker |-> installs + 1]
    /\ UNCHANGED <<rev, marker, st, attempts>>

\* The install the app names now is the one last tried.
Same == installed.rev = rev /\ (marker = 0 \/ installed.marker = marker)

\* A check (the app's folder changed, or a retry's wait ended): a new install is tried, and a failed one again.
\* ReloadAttempts::due.
Try ==
    /\ st # "trying"
    /\ ~Same \/ st = "retrying"
    /\ st' = "trying"
    /\ IF Same
          THEN /\ attempts' = attempts + 1
               /\ UNCHANGED <<rev, marker>>
          ELSE /\ attempts' = 1
               /\ rev' = installed.rev
               /\ marker' = installed.marker
    /\ UNCHANGED <<installed, installs>>

\* A try's end. ReloadAttempts::ended.
End(outcome) ==
    /\ st = "trying"
    /\ st' = CASE outcome = "loaded" -> "loaded"
               [] outcome = "incompatible" -> "incompatible"
               [] OTHER -> IF attempts < MaxAttempts THEN "retrying" ELSE "givenup"
    /\ UNCHANGED <<installed, installs, rev, marker, attempts>>

NextWith(E(_)) ==
    \/ \E r \in Revisions \cup {0} : Install(r)
    \/ Try
    \/ \E o \in Outcomes : E(o)

Next == NextWith(End)

Spec == Init /\ [][Next]_vars /\ WF_vars(Try) /\ WF_vars(\E o \in Outcomes : End(o))

-----------------------------------------------------------------------------
(* Properties *)

\* One install is tried at most MaxAttempts times.
Bounded == attempts <= MaxAttempts

\* A failed try is given up on only after the last allowed: a failure that may pass is tried again.
GivesUpOnlyAtMax == st = "givenup" => attempts = MaxAttempts

\* An install that loaded, cannot load, or was given up on is never tried again; only another install is.
SettledStays ==
    [][(st \in {"loaded", "incompatible", "givenup"} /\ rev' = rev /\ marker' = marker) => (st' = st)]_vars

\* A failed try that may pass is tried again.
Retried == st = "retrying" ~> st = "trying"

=============================================================================
