------------------------------ MODULE WTouchPanCoastForever ------------------------------
\* Reversed witness: a coast that need never slow to rest (no fairness on its end), so the window is asked for frames
\* for ever. Settles must reject it.
EXTENDS MCTouchPan

BrokenSpec == Init /\ [][Next]_vars /\ WF_vars(Frame)
=============================================================================
