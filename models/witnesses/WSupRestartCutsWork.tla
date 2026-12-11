------------------------ MODULE WSupRestartCutsWork ------------------------
\* Reversed witness: the person's restart taken wherever the driver is, as a /restart that ended the driver without
\* asking what runs would: a turn open is cut (End), and child agents or the harness's own work are ended with an idle
\* driver. RestartNeverCutsWork must reject it.
EXTENDS MCSupervisor

RestartAnyway(x) == x.phase \in {"idle", "working"} /\ ~x.down
RelaunchAnyway(x) ==
    [(IF x.phase = "working" THEN End(x) ELSE QuietEnd(x)) EXCEPT !.retiring = TRUE, !.rl = TRUE, !.rq = TRUE]

BrokenSpec == Init /\ [][Next \/ PersonRestartWith(RestartAnyway, RelaunchAnyway)]_vars
=============================================================================
