----------------------- MODULE WSupRestartExitCrash -----------------------
\* Reversed witness: a driver that exits while the person's restart stops its turn is abandoned as a crash (the code
\* of 194646b1, found by review): it shows down, owes a recovery, and the person's words written into the turn are cut.
\* RestartExitNoCrash must reject it.
EXTENDS MCSupervisor

BrokenSpec == Init /\ [][Next \/ ExitWith(LAMBDA x : ExitedVia(Abandon, x))]_vars
=============================================================================
