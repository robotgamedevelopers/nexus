----------------------- MODULE WDisconnectedTerminal -----------------------
\* Reversed witness: the card covers every tab, terminals too, so a terminal
\* cannot be used while the server is gone. TerminalsFree must reject it.
EXTENDS Disconnected

Everywhere(n, t) == n = "shown"

BrokenSelect(k) ==
    /\ tab' = k
    /\ popup' = Everywhere(notice, k)
    /\ UNCHANGED <<net, seen, notice, waited>>

BrokenPass ==
    /\ seen' = net
    /\ notice' = NextNotice(notice, net, waited)
    /\ waited' = (notice' = "grace" /\ notice = "grace" /\ waited)
    /\ popup' = Everywhere(notice', tab)
    /\ <<seen', notice', waited', popup'>> # <<seen, notice, waited, popup>>
    /\ UNCHANGED <<net, tab>>

BrokenNext == Down \/ Up \/ Wait \/ BrokenPass \/ \E k \in Kinds : BrokenSelect(k)

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
