---------------------------- MODULE BusHoldTrace ----------------------------
\* A walk of the code (tests/model/bus_hold_walk.cpp: the real Hub on a DurableStore, ada sending bo native messages
\* while bo's person queues prompts and bo's turns run) replayed in BusHold.tla: each row's step taken by the model's
\* action, and bo's queue, held mail, waiting prompts, open turn, what bo was given and what was lost after it matching
\* the model's; a send's receipt says it is queued exactly when the model holds it.
EXTENDS BusHold, BusHoldTraceData
VARIABLE row
traceVars == <<vars, row>>

Do(t) == CASE t.op = "queue" -> IF ENABLED Queue(t.x) THEN Queue(t.x) ELSE UNCHANGED vars
           [] t.op = "send" -> IF ENABLED Send(t.x) THEN Send(t.x) ELSE UNCHANGED vars
           [] t.op = "release" -> IF ENABLED Release THEN Release ELSE UNCHANGED vars
           [] t.op = "take" -> IF ENABLED Take THEN Take ELSE UNCHANGED vars
           [] t.op = "start" -> IF ENABLED Start THEN Start ELSE UNCHANGED vars
           [] t.op = "end" -> IF ENABLED End THEN End ELSE UNCHANGED vars
           [] t.op = "restart" -> Restart

TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Do(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

TraceMatches == /\ queue = Trace[row].queue
                /\ held = Trace[row].held
                /\ waiting = Trace[row].waiting
                /\ turn = Trace[row].turn
                /\ given = Trace[row].given
                /\ lost = Trace[row].lost
                /\ Trace[row].op = "send" => (Trace[row].queued <=> Trace[row].x \in Range(held))
=============================================================================
