-------------------------- MODULE WSprintRehookKept -------------------------
\* Reversed witness: a helper that keeps the record when the AI's unhook is refused (its row already unhooked by the
\* coordinator), so a later "hook in first" from a nova-sprint before #865 hooks back in an AI that chose to leave.
\* RehookOnlyOwn must reject it.
EXTENDS SprintRehook

UnhookKept ==
    /\ Step
    /\ own' = "none" /\ UNCHANGED <<fresh, sprint, record>>
    /\ Ev("unhook", "other", "none", FALSE)

BrokenSpec == Init /\ [][Next \/ UnhookKept]_vars
=============================================================================
