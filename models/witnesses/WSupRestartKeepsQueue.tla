----------------------- MODULE WSupRestartKeepsQueue -----------------------
\* Reversed witness: the person's restart that keeps what the person queued, as the restart of 2026-12-11's earlier
\* rounds did ("no blank slate"), before the owner's "both should clear everything": the queue goes to the new driver.
\* RestartLeavesBlankSlate must reject it.
EXTENDS MCSupervisor

BrokenSpec == Init /\ [][Next \/ \E p \in BOOLEAN : PersonRestartVia(LAMBDA x : BlankStopWith(TRUE, x), RelaunchedBy, p)]_vars
=============================================================================
