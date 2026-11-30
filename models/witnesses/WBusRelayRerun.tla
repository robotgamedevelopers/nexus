------------------------- MODULE WBusRelayRerun -------------------------
\* Reversed witness: a nonce read again while its send runs, or once it is
\* answered, starts another nova-bus send: the message goes twice.
\* NeverTwice must reject it.
EXTENDS BusRelay

Rerun(n) ==
    /\ driver = "live" /\ n \in known /\ runs[n] < 2
    /\ asked' = asked \cup {n}
    /\ Start(n)
    /\ UNCHANGED <<appended, result, driver>>

BrokenSpec == Init /\ [][Next \/ \E n \in Nonces : Rerun(n)]_vars
=============================================================================
