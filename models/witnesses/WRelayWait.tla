---------------------------- MODULE WRelayWait ----------------------------
\* A failed wait discards unwritten actions without reporting them.
EXTENDS RelayLife

BrokenNext == (Next /\ ~WaitFailed) \/ WaitFailedWith(Lost)
BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
