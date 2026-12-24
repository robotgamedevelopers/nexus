--------------------------- MODULE FindCursorTrace ---------------------------
\* A walk of the code (app/window/tests/find_walk.cpp: TranscriptFind over a transcript that grows at both ends, loses
\* entries and changes its query) replayed in FindCursor.tla: each row's step taken by the model's action, and the
\* transcript's counts and the cursor after it matching the model's.
EXTENDS FindCursor, FindCursorTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

Do(t) == CASE t.op = "arrive" -> IF ENABLED Arrive(t.n) THEN Arrive(t.n) ELSE UNCHANGED vars
           [] t.op = "backfill" -> IF ENABLED Backfill(t.n) THEN Backfill(t.n) ELSE UNCHANGED vars
           [] t.op = "remove" -> IF ENABLED Remove(t.i) THEN Remove(t.i) ELSE UNCHANGED vars
           [] t.op = "requery" -> IF ENABLED Requery(t.counts) THEN Requery(t.counts) ELSE UNCHANGED vars
           [] t.op = "next" -> IF ENABLED Step(1) THEN Step(1) ELSE UNCHANGED vars
           [] t.op = "previous" -> IF ENABLED Step(-1) THEN Step(-1) ELSE UNCHANGED vars

TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Do(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

TraceMatches == /\ trans = Trace[row].trans
            /\ cursor = Trace[row].cursor
=============================================================================
