-------------------- MODULE WClientRestartNoDeadline --------------------
\* Reversed witness: the old window gives up only when the new one's socket closes, with no deadline. A new window that
\* hangs (it never takes the lock, or never opens) keeps the restart under way for good, the old window holding no lock
\* and saving nothing. RestartEnds must reject it.
EXTENDS ClientRestart

FailsOnlyOnClose ==
    /\ old = "waiting"
    /\ ~said
    /\ new = "dead"
    /\ old' = "stopping"
    /\ UNCHANGED <<new, lock, said>>

BrokenNext == Spawn \/ Release \/ OldExits \/ FailsOnlyOnClose \/ OldKills \/ OldReclaims \/ NewNext \/ Done

BrokenSpec == Init /\ [][BrokenNext]_vars
    /\ WF_vars(Release) /\ WF_vars(OldExits) /\ WF_vars(FailsOnlyOnClose) /\ WF_vars(OldKills) /\ WF_vars(OldReclaims)
=============================================================================
