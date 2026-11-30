----------------------- MODULE WBusReleaseKillEarly -----------------------
\* Reversed witness: a hook still releasing its inbox is killed at a fixed
\* wait shorter than its own bound on a clean exit (2.5 s against nova-bus's
\* 4 s, until 2026-11-30): its key outlives it. NextClaimsAtOnce must reject it.
EXTENDS BusRelease

KillReleasing(h) ==
    /\ phase = "releasing"
    /\ hook[h] = "term"
    /\ hook' = [hook EXCEPT ![h] = "gone"]
    /\ key' = [key EXCEPT ![h] = "stale"]
    /\ UNCHANGED <<kind, phase, redis, hungEver>>

BrokenSpec == Init /\ [][Next \/ \E h \in Hooks : KillReleasing(h)]_vars
=============================================================================
