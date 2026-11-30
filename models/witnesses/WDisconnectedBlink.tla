------------------------- MODULE WDisconnectedBlink -------------------------
\* Reversed witness: a card shown goes back to waiting out a new grace while
\* the link is still down (the grace timed from each frame that finds it
\* lost): the card blinks off and on. NoBlink must reject it.
EXTENDS Disconnected

Rearms(n, l, w) ==
    IF l = "up" THEN "live"
    ELSE IF n = "grace" /\ w THEN "shown"
    ELSE "grace"

BrokenNext == (Next /\ ~Pass) \/ PassWith(Rearms)

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
