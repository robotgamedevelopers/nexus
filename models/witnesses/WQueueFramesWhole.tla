------------------------- MODULE WQueueFramesWhole -------------------------
\* Reversed witness: the diff sends a changed queue whole (format 6's), under
\* a pacer that counts only the prompts after the run the window holds: each
\* step past the first frame is sent whole again. FrameFits must reject it.
EXTENDS QueueFrames

BrokenSend == \E i \in 1 .. Len(sent), st \in Steps : SendWith(i, st, WholeCost)

BrokenNext == (Next /\ ~Send) \/ BrokenSend

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
