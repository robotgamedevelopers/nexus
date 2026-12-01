------------------------- MODULE WSupStopIdleAnyway -------------------------
\* Reversed witness: a stop with no turn open writes a stop of the last turn though nothing outlived it (no child
\* agents, no work of the harness's own), as a supervisor that skipped the check of Supervisor::stop would.
\* AgentStopForLast must reject it.
EXTENDS MCSupervisor

StopIdle ==
    /\ Keep
    /\ s.phase = "idle" /\ s.open = 0 /\ s.cont = 0 /\ s.next > 1 /\ ~s.agents /\ ~s.busy
    /\ s' = StopAgents([Fresh EXCEPT !.asked = TRUE])

BrokenSpec == Init /\ [][Next \/ StopIdle]_vars
=============================================================================
