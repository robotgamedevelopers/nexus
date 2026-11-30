---------------------- MODULE WBusRelaySwapRunning ----------------------
\* Reversed witness: the server's image is swapped while a send runs. The
\* new image does not know it, so its end is never answered and the driver
\* waits on. NeverLost must reject it.
EXTENDS BusRelay

SwapAny ==
    /\ known' = {}
    /\ UNCHANGED <<asked, noted, runs, pend, appended, result, answer, told, driver>>

BrokenSpec == Init /\ [][Next \/ SwapAny]_vars
        /\ \A n \in Nonces : WF_vars(Append(n) \/ Fail(n) \/ Unknown(n)) /\ WF_vars(Answer(n)) /\ WF_vars(Tell(n))
=============================================================================
