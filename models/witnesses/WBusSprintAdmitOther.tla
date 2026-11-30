----------------------- MODULE WBusSprintAdmitOther -----------------------
\* Reversed witness: mail from a sender no roster lists, other than the
\* sprint, or from a name that holds '/', shown as the AI's turn.
\* OnlyRosterOrSprintShown must reject it.
EXTENDS BusSprintMail

AdmitOther ==
    /\ queue # <<>>
    /\ LET m == Head(queue) IN
        /\ m \notin ready /\ m \notin retained /\ m \notin store
        /\ mail[m].from \in {"stranger", "slashed"}
        /\ Show(m, {"note"})
    /\ UNCHANGED <<mail, queue, acked, desk, took, nags, counted, restarts>>

BrokenSpec == Init /\ [][Next \/ AdmitOther]_vars
=============================================================================
