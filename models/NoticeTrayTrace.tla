---------------------------- MODULE NoticeTrayTrace ----------------------------
\* A walk of the code (tests/model/notice_tray_walk.cpp: NoticeTray with a stand-in shell over three sessions)
\* replayed in NoticeTray.tla: each row's operation taken by the model's action, and the outstanding sessions, the
\* shell's balloon and icon, and a click's answer after it matching the model's.
EXTENDS NoticeTray, NoticeTrayTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

Do(t) == CASE t.op = "post" -> Post(t.s)
           [] t.op = "withdraw" -> Withdraw(t.s)
           [] t.op = "click" -> Click
           [] t.op = "iconclick" -> IconClick
           [] t.op = "gone" -> Gone

TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Do(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

TraceMatches == /\ out = Trace[row].out
                /\ balloon = Trace[row].balloon
                /\ icon = Trace[row].icon
                /\ last.got = Trace[row].got
=============================================================================
