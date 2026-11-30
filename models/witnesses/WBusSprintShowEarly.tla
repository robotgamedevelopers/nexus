------------------------ MODULE WBusSprintShowEarly ------------------------
\* Reversed witness: a deal shown as it came while its take has not ended
\* (or never started), so the AI and the server's take race for it.
\* DealShownAfterTake must reject it.
EXTENDS BusSprintMail

ShowEarly ==
    /\ queue # <<>>
    /\ LET m == Head(queue) IN
        /\ m \notin ready /\ m \notin retained /\ m \notin store
        /\ mail[m].from = "sprint" /\ "deal" \in Kept(m)
        /\ ~(desk.id = m /\ desk.run = "ended")
        /\ Show(m, Kept(m))
    /\ UNCHANGED <<mail, queue, acked, desk, took, nags, counted, restarts>>

BrokenSpec == Init /\ [][Next \/ ShowEarly]_vars
=============================================================================
