-------------------- MODULE WStopGreyAwaitOutOfCredits --------------------
\* Reversed witness (review of #1793): a peer out of credits read as one that may still reply. AwaitHeldOnlyIfLive must reject it.
EXTENDS StopGrey
=============================================================================
