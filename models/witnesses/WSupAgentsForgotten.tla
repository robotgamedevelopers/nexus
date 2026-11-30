------------------------ MODULE WSupAgentsForgotten -------------------------
\* Reversed witness: the server stops while child agents (or the harness's own work) outlive the last turn, and the
\* mark it keeps is the open turn and owed work alone, so the next server never tells the AI to go on.
\* AgentsSurviveStop must reject it.
EXTENDS MCSupervisor

ShutdownForgetting ==
    /\ ~s.down
    /\ Keep
    /\ s' = LET x == [Fresh EXCEPT !.down = TRUE, !.mark = s.open # 0 \/ OwedWork(s), !.owe = FALSE,
                                   !.owework = FALSE] IN
            CASE x.phase \in {"none", "ending"} -> x
              [] x.open # 0                     -> End(x)
              [] OTHER                          -> QuietEnd(x)
=============================================================================
