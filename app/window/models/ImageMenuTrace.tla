-------------------------- MODULE ImageMenuTrace --------------------------
\* A walk of the code (app/window/tests/image_menu_walk.cpp) replayed in ImageMenu.tla: each row's event taken by the
\* model's action, and the code's phase, light, copy and pass after it matching the model's. An event the model does
\* not take is replayed as no step, so the code's state after it differs and Matches fails.
EXTENDS ImageMenu, ImageMenuTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

\* An event the menu does not take: nothing changes, and it copied nothing.
Idle(act) == UNCHANGED <<phase, fresh, moved, lit, keyed>> /\ Did(act, FALSE, TRUE, "none", FALSE)

Apply(t) == CASE t.op = "down" -> Down(t.secondary, t.onImage, t.onRow)
              [] t.op = "move" -> IF phase # "closed" THEN Move(t.far, t.onRow) ELSE Idle("move")
              [] t.op = "up" -> IF phase = "held" THEN Up(t.onRow) ELSE Idle("up")
              [] t.op = "key" -> IF phase = "open" THEN Key(t.key) ELSE Idle("key")
              [] t.op = "cancel" -> IF phase # "closed" THEN Cancel ELSE Idle("cancel")

TraceInit == Init /\ row = 0
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Apply(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

\* After each row: the code's phase and light are the model's, and the row copied, and passed its press on, exactly
\* when the model's step did.
Matches == row = 0 \/
           /\ phase = Trace[row].phase
           /\ lit = Trace[row].lit
           /\ (Trace[row].op \in {"down", "up", "key"} => last.copied = Trace[row].copied)
           /\ (Trace[row].op = "down" => last.passed = Trace[row].passed)
=============================================================================
