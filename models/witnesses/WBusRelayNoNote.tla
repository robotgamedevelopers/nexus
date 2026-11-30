------------------------- MODULE WBusRelayNoNote --------------------------
\* Reversed witness: a send is not noted in the store, so an image after a
\* swap, reading the nonce again, sends it again. NeverTwice must reject it.
EXTENDS BusRelay

ReadForgetting(n) ==
    /\ driver = "live" /\ n \in asked /\ n \notin known /\ runs[n] < 2
    /\ asked' = asked
    /\ Start(n)
    /\ UNCHANGED <<appended, result, driver>>

BrokenSpec == Init /\ [][Next \/ \E n \in Nonces : ReadForgetting(n)]_vars
=============================================================================
