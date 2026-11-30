------------------------------ MODULE FoldsTrace ------------------------------
\* A walk of the code (tests/model/fold_walk.cpp: two windows' FoldView and the server's FoldTable) replayed in
\* Folds.tla: each row's step taken by the model's action, and what each window shows and what the server holds after
\* it matching the model's. A step the model does not allow is replayed as no step, so Matches fails after it.
EXTENDS Folds, FoldsTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

TraceWindows == {"w1", "w2"}
TraceEntries == 1..EntryCount

Step(t) == CASE t.op = "choose" -> IF ENABLED Choose(t.w, t.e) THEN Choose(t.w, t.e) ELSE UNCHANGED vars
             [] t.op = "apply" -> IF ENABLED Apply(t.w) THEN Apply(t.w) ELSE UNCHANGED vars
             [] t.op = "deliver" -> Deliver(t.w)

TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Step(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

Matches == /\ \A w \in Windows, e \in Entries : Shown(w, e) = Trace[row].shown[w][e]
           /\ \A e \in Entries : over[e] = Trace[row].over[e]
=============================================================================
