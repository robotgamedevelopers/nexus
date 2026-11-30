------------------------ MODULE WQueueFramesUnpaced ------------------------
\* Reversed witness: the sender sends the server's state as it holds it, with
\* no pacer (main before the pacer): a queue longer than one frame goes in
\* one diff. FrameFits must reject it.
EXTENDS QueueFrames

BrokenSend == \E i \in 1 .. Len(sent) : SendWith(i, q, Cost)

BrokenNext == (Next /\ ~Send) \/ BrokenSend

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
