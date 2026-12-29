------------------------- MODULE ProblemLinesTrace -------------------------
(* The real WindowShell's lines (app/window/tests/problem_lines_walk.cpp): what was done, and then the lines, the tab in *)
(* front and the tabs that stand as the code has them. Each must be the model's step.                                    *)
EXTENDS ProblemLines, Sequences, ProblemLinesTraceData

VARIABLE at
tvars == <<open, showing, held, written, at>>

Is(r) == open = r.open /\ showing = r.showing /\ held = r.held
Step(r) == /\ CASE r.op = "select" -> Select(r.tab)
                [] r.op = "key" -> Key(r.text)
                [] r.op = "write" -> WriteFor(r.tab, r.text)
                [] r.op = "behind" -> SendBehind(r.tab)
                [] r.op = "close" -> Close(r.tab)
           /\ open' = r.open /\ showing' = r.showing /\ held' = r.held
TraceInit == Init /\ Is(Trace[1]) /\ at = 1
TraceNext == at < Len(Trace) /\ at' = at + 1 /\ Step(Trace[at + 1])
TraceSpec == TraceInit /\ [][TraceNext]_tvars
Matches == at < Len(Trace) => ENABLED TraceNext
=============================================================================
