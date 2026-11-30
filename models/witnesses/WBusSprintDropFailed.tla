------------------------ MODULE WBusSprintDropFailed ------------------------
\* Reversed witness: a deal whose take failed acknowledged with nothing
\* shown, so the AI never learns it holds the card. AckedIsHandled must
\* reject it.
EXTENDS BusSprintMail

DropFailed ==
    /\ queue # <<>>
    /\ LET m == Head(queue) IN
        /\ m \notin ready /\ m \notin store
        /\ mail[m].from = "sprint" /\ desk.id = m /\ desk.run = "ended" /\ desk.out = "failed"
        /\ ready' = ready \cup {m}
    /\ UNCHANGED <<mail, queue, acked, store, shown, retained, desk, took, nags, counted, restarts>>

BrokenSpec == Init /\ [][Next \/ DropFailed]_vars
=============================================================================
