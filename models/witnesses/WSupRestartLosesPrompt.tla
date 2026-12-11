----------------------- MODULE WSupRestartLosesPrompt -----------------------
\* Reversed witness: the person's restart that drops what waits for the driver, as a restart made of the blank slate
\* would (the person's stop drops the queue; a restart must not: "Restart should restart."). RestartKeepsPrompts must
\* reject it.
EXTENDS MCSupervisor

LosesPrompt(p, x) ==
    LET y == RelaunchedBy(p, x) IN
    IF y.waiting # <<>> THEN [y EXCEPT !.waiting = Tail(@), !.fate[Head(y.waiting)] = "cut"] ELSE y

BrokenSpec == Init /\ [][Next \/ \E p \in BOOLEAN : PersonRestartWith(LosesPrompt, p)]_vars
=============================================================================
