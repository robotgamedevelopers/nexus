-------------------- MODULE WStopGreyAwaitByPeerPip --------------------
\* Reversed witness (review of #1793): the peer judged by its shown pip, so its declaration (or a cycle of waits) held the sender blue. AwaitHeldOnlyIfLive must reject it.
EXTENDS StopGrey
=============================================================================
