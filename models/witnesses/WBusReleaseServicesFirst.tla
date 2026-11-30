--------------------- MODULE WBusReleaseServicesFirst ---------------------
\* Reversed witness: the stop ends the services (the bus's Redis among them)
\* before the bus hooks have released their inboxes, as nexus-server did until
\* 2026-11-30: a hook's release then finds no Redis and its key outlives the
\* server. NextClaimsAtOnce must reject it.
EXTENDS BusRelease

EarlyStop ==
    /\ kind = "stop"
    /\ phase = "releasing"
    /\ phase' = "stopped"
    /\ redis' = FALSE
    /\ UNCHANGED <<kind, hook, key, hungEver>>

\* The hooks still end before the process does.
EarlyExit ==
    /\ kind = "stop" /\ phase = "stopped" /\ AllGone
    /\ phase' = "exited"
    /\ UNCHANGED <<kind, hook, key, redis, hungEver>>

BrokenNext ==
    \/ \E h \in Hooks : Term(h) \/ Release(h) \/ Exit(h) \/ Hang(h) \/ Kill(h)
    \/ EarlyStop
    \/ EarlyExit
    \/ ExitServer /\ kind = "swap"

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
