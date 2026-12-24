------------------------- MODULE AppPromptTrace -------------------------
EXTENDS AppPrompt, AppPromptTraceData

VARIABLES cursor, legal
Start == cursor = 1 /\ legal = TRUE /\ Init
Advance ==
    IF cursor = Len(Trace) THEN UNCHANGED <<cursor, legal, vars>>
    ELSE LET r == Trace[cursor+1] IN
         /\ cursor' = cursor + 1
         /\ legal' = Allowed(state, IF r.op = "next" THEN "complete" ELSE r.op)
         /\ owed' = Owed(state, r.op, owed)
         /\ sent' = IF r.op = "enqueue" THEN sent+1 ELSE sent
         /\ desired' = IF r.op = "publish" THEN r.input ELSE desired
         \* The drainer finishes a row and claims the next with nothing to see between the two.
         /\ state' = IF r.op = "next" THEN Step(Step(state, "complete", 0, <<>>), "claim", 0, <<>>)
                     ELSE Step(state, r.op, sent', r.input)

Matches == legal /\ Accounted /\ state = Trace[cursor].observed
=========================================================================
