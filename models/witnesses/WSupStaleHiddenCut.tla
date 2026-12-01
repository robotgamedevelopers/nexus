------------------------ MODULE WSupStaleHiddenCut ------------------------
\* Reversed witness: a stale driver retired at its idle point whatever its harness reports, as #522 had it (Drivers
\* retired every adopted driver once no turn was open and its driver said no child agents and no busy). A Claude
\* driver's harness runs work its driver does not report (a Monitor watcher, a session schedule), and that work ends
\* with the retirement. StaleRetireNeverCutsWork must reject it.
EXTENDS MCSupervisor

QuietWhateverItReports(x) ==
    /\ x.stale /\ x.phase = "idle" /\ x.open = 0 /\ x.waiting = <<>> /\ x.cont = 0
    /\ ~x.agents /\ ~x.busy /\ ~x.down /\ ~x.hold

BrokenSpec == Init /\ [][Next \/ RetireStaleWith(QuietWhateverItReports, StaleEnd)]_vars
=============================================================================
