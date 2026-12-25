------------------------ MODULE WDisconnectedSticky ------------------------
\* Reversed witness: once shown, the card stays when the link is heard again
\* (only a relaunch clears it). ReconnectClears must reject it.
EXTENDS Disconnected

Sticks(n, l, w) ==
    IF n = "shown" THEN "shown"
    ELSE NextNotice(n, l, w)

BrokenNext == (Next /\ ~Pass) \/ PassWith(Sticks)

BrokenSpec == Init /\ [][BrokenNext]_vars /\ WF_vars(PassWith(Sticks)) /\ WF_vars(Wait)
=============================================================================
