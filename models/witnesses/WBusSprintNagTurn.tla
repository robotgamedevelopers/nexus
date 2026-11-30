------------------------- MODULE WBusSprintNagTurn -------------------------
\* Reversed witness: the sprint's nag (NUDGE, a MERGING line) shown as the
\* AI's turn, as every message from the sprint was before its subjects were
\* read. NagsNeverShownOrKept must reject it.
EXTENDS BusSprintMail

NagTurn ==
    /\ queue # <<>>
    /\ LET m == Head(queue) IN
        /\ m \notin ready /\ m \notin retained /\ m \notin store
        /\ mail[m].from = "sprint" /\ "nag" \in mail[m].lines
        /\ Show(m, (mail[m].lines \cap {"nag", "note"}))
    /\ UNCHANGED <<mail, queue, acked, desk, took, nags, counted, restarts>>

BrokenSpec == Init /\ [][Next \/ NagTurn]_vars
=============================================================================
