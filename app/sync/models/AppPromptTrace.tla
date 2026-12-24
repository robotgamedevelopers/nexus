------------------------- MODULE AppPromptTrace -------------------------
EXTENDS AppPrompt, AppPromptTraceData

VARIABLE cursor
Start == cursor = 1 /\ Init
Advance ==
    IF cursor = Len(Trace) THEN UNCHANGED <<cursor, vars>>
    ELSE LET r == Trace[cursor+1] IN
         /\ cursor' = cursor + 1
         /\ sent' = IF r.op = "enqueue" THEN sent+1 ELSE sent
         /\ desired' = IF r.op = "publish" THEN r.input ELSE desired
         /\ state' = Step(state, r.op, sent', r.input)

Matches == state = Trace[cursor].observed
=========================================================================
