------------------------- MODULE WSupStaleCutsTurn -------------------------
\* Reversed witness: a stale driver retired as soon as it is adopted, wherever it is, as a server that ended every
\* adopted driver at once would: a turn open is cut (End), and child agents or the harness's own work are ended with
\* an idle driver. StaleRetireNeverCutsWork must reject it.
EXTENDS MCSupervisor

RetireAnyway(x) == x.stale /\ x.phase \in {"idle", "working"}
EndAnyway(x) == [(IF x.phase = "working" THEN End(x) ELSE QuietEnd(x)) EXCEPT !.retiring = TRUE, !.sr = TRUE]

BrokenSpec == Init /\ [][Next \/ RetireStaleWith(RetireAnyway, EndAnyway)]_vars
=============================================================================
