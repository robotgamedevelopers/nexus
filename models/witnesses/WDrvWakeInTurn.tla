------------------------- MODULE WDrvWakeInTurn --------------------------
\* Reversed witness: the driver wakes the AI whenever the harness writes for no running prompt, without checking that
\* no turn is open or that it already woke: a turn the harness began itself while a Nexus turn waits to start, or a
\* second message of one already held, opens another turn. WakeGate must reject it.
EXTENDS ClaudeDriver

BrokenWake ==
    /\ phase = "ready"
    /\ ~Running
    /\ woke' = (open = 0)
    /\ wrote' = <<W("wake", 0)>>
    /\ UNCHANGED <<phase, resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secretVars, own, ghost>>

BrokenSpec == Init /\ [][Next \/ S(BrokenWake)]_vars
=============================================================================
