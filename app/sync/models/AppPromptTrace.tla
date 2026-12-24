------------------------- MODULE AppPromptTrace -------------------------
EXTENDS AppPrompt, AppPromptTraceData

VARIABLES cursor, legal
Start == cursor = 1 /\ legal = TRUE /\ Init
Advance ==
    IF cursor = Len(Trace) THEN UNCHANGED <<cursor, legal, vars>>
    ELSE LET r == Trace[cursor+1] IN
         /\ cursor' = cursor + 1
         /\ legal' = Allowed(state, r.op)
         /\ owed' = Owed(state, r.op, owed)
         /\ sent' = IF r.op = "enqueue" THEN sent+1 ELSE sent
         /\ desired' = IF r.op = "publish" THEN r.input ELSE desired
         /\ state' = Step(state, r.op, sent', r.input)

Matches == legal /\ Accounted /\ state = Trace[cursor].observed
=========================================================================
