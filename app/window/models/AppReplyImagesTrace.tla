------------------------ MODULE AppReplyImagesTrace ------------------------
\* A walk of the code (app/window/tests/reply_images_walk.cpp) replayed in AppReplyImages.tla: each row's step taken by the
\* model's action, and the code's slots and tries after it matching the model's. A step the model does not allow is
\* replayed as no step, so the code's state after it differs and Matches fails.
EXTENDS AppReplyImages, AppReplyImagesTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

TraceRefs == 1..RefCount
TraceAllowed == 1..AllowedCount

Apply(t) == CASE t.op = "want" -> IF slot[t.ref] = "none" THEN Draw(t.ref) ELSE UNCHANGED vars
              [] t.op = "issue" -> IF t.refs # {} /\ ENABLED Issue(t.refs) THEN Issue(t.refs) ELSE UNCHANGED vars
              [] t.op = "answer" -> IF ENABLED Answer(t.ref, t.kind) THEN Answer(t.ref, t.kind) ELSE UNCHANGED vars
              [] t.op = "trim" -> IF t.refs # {} /\ ENABLED Evict(t.refs) THEN Evict(t.refs) ELSE UNCHANGED vars

TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Apply(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

Matches == /\ \A r \in Refs : slot[r] = Trace[row].slot[r]
           /\ \A r \in Refs : tries[r] = Trace[row].tries[r]
=============================================================================
