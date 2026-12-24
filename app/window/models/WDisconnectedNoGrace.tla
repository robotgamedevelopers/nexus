------------------------ MODULE WDisconnectedNoGrace ------------------------
\* Reversed witness: the window shows the card the frame it finds the link
\* lost, with no grace: a handover that reconnects at once flashes it.
\* NoFlash must reject it.
EXTENDS Disconnected

AtOnce(n, l, w) == IF l = "up" THEN "live" ELSE "shown"

BrokenNext == (Next /\ ~Pass) \/ PassWith(AtOnce)

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
