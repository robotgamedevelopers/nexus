-------------------- MODULE WStopGreyAwaitComesBack --------------------
\* Reversed witness (review of #1793): an ended wait left in the server's map and recomputed, so the peer at work again brought it back. AwaitHeldOnlyIfLive must reject it.
EXTENDS StopGrey
=============================================================================
