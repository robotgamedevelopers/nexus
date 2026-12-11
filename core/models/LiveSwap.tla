---------------------------- MODULE LiveSwap ----------------------------
(***************************************************************************)
(* The live-swap caller: begin a candidate, hold probation, promote only  *)
(* after the hold, or roll back. Mode "earlypromote" promotes with no     *)
(* hold (NoEarlyPromote fails). Mode "brick" ends the process (NeverBrick *)
(* fails). The caller mode leaves both actions disabled. This is not      *)
(* CoreSupervisor.Next; that machine is unchanged.                        *)
(***************************************************************************)

CONSTANTS Mode
ASSUME Mode \in {"caller", "earlypromote", "brick"}

VARIABLES phase, held, promoted, bricked, cand
vars == <<phase, held, promoted, bricked, cand>>

Init ==
    /\ phase = "idle"
    /\ held = FALSE
    /\ promoted = FALSE
    /\ bricked = FALSE
    /\ cand = "none"

Begin ==
    /\ phase \in {"idle", "rolled", "running"}
    /\ phase' = "checking"
    /\ cand' = "b"
    /\ held' = FALSE
    /\ promoted' = FALSE
    /\ bricked' = FALSE

CheckPass ==
    /\ phase = "checking"
    /\ phase' = "probation"
    /\ UNCHANGED <<held, promoted, bricked, cand>>

Hold ==
    /\ phase = "probation"
    /\ held = FALSE
    /\ held' = TRUE
    /\ UNCHANGED <<phase, promoted, bricked, cand>>

Promote ==
    /\ phase = "probation"
    /\ held = TRUE
    /\ phase' = "running"
    /\ promoted' = TRUE
    /\ held' = TRUE
    /\ UNCHANGED <<bricked, cand>>

Crash ==
    /\ phase = "probation"
    /\ phase' = "rolled"
    /\ cand' = "none"
    /\ held' = FALSE
    /\ promoted' = FALSE
    /\ UNCHANGED bricked

Abort ==
    /\ phase \in {"checking", "probation"}
    /\ phase' = "rolled"
    /\ cand' = "none"
    /\ held' = FALSE
    /\ promoted' = FALSE
    /\ UNCHANGED bricked

EarlyPromote ==
    /\ Mode = "earlypromote"
    /\ phase = "probation"
    /\ held = FALSE
    /\ phase' = "running"
    /\ promoted' = TRUE
    /\ UNCHANGED <<held, bricked, cand>>

Brick ==
    /\ Mode = "brick"
    /\ phase \in {"checking", "probation"}
    /\ bricked' = TRUE
    /\ phase' = "dead"
    /\ UNCHANGED <<held, promoted, cand>>

\* A real successor from dead so a bricked state is not also a deadlock.
Park ==
    /\ phase = "dead"
    /\ held' = ~held
    /\ UNCHANGED <<phase, promoted, bricked, cand>>

Next ==
    \/ Begin
    \/ CheckPass
    \/ Hold
    \/ Promote
    \/ Crash
    \/ Abort
    \/ EarlyPromote
    \/ Brick
    \/ Park

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in {"idle", "checking", "probation", "running", "rolled", "dead"}
    /\ held \in BOOLEAN
    /\ promoted \in BOOLEAN
    /\ bricked \in BOOLEAN
    /\ cand \in {"none", "b"}

NoEarlyPromote == promoted => held
NeverBrick == bricked = FALSE
NoPromoteOnRollback == (phase = "rolled") => ~promoted

=============================================================================
