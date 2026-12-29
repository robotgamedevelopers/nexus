--------------------------- MODULE WReconnectHotLoop ---------------------------
\* Reversed witness: any hearing ends the backoff, as v1.0.80 had it, where a server that runs can put the window out.
\* FirstHearingWaits must reject it.
EXTENDS Reconnect

BrokenHear == HearWith(TRUE)

BrokenNext == (Next /\ ~Hear) \/ BrokenHear

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
