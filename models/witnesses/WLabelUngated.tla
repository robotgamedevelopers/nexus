---------------------------- MODULE WLabelUngated ----------------------------
\* Reversed witness: the frame takes the program's title at once, with the
\* foreground of the last poll, as terminals.cpp observe did before
\* waitTitle (window_terminal on Linux, 2026-12-12). ssh's remote side sets
\* its title before the 250 ms poll sees ssh; that title becomes the label
\* to return to. BeforeIsLocal must reject it.
EXTENDS TabLabelForeground

BrokenFrame(late) ==
    /\ (Owed /\ masking /\ tail /\ remote = NoRemote) => ~late
    /\ seen' = shared
    /\ taken' = prog
    /\ pending' = FALSE
    /\ waiting' = ""
    /\ done' = FALSE
    /\ covers' = FALSE
    /\ owed' = FALSE
    /\ Observe(shared, prog, late)
    /\ UNCHANGED <<envVars, shared, phase, polled>>

BrokenSpec == FInit /\ [][Env \/ Poll \/ \E late \in BOOLEAN : BrokenFrame(late)]_fvars
=============================================================================
