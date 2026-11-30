------------------------- MODULE WBusRelayEarly -------------------------
\* Reversed witness: a send is answered as sent as soon as it starts, before
\* nova-bus has taken the message (which it may then refuse).
\* NoFalseReceipt must reject it.
EXTENDS BusRelay

AnswerEarly(n) ==
    /\ n \in known /\ pend[n] > 0 /\ answer[n] = "none"
    /\ answer' = [answer EXCEPT ![n] = "receipt"]
    /\ UNCHANGED <<asked, noted, known, runs, pend, appended, result, told, driver>>

BrokenSpec == Init /\ [][Next \/ \E n \in Nonces : AnswerEarly(n)]_vars
=============================================================================
