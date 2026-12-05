------------------------- MODULE PromptHistoryTrace -------------------------
\* A walk of the code (tests/model/prompt_history_walk.cpp: PromptHistory and promptHistoryOf over an AI tab whose
\* draft the person types, edits, moves the caret in, sends, escapes and switches between two sessions, each with the
\* transcript of what was sent in it) replayed in PromptHistory.tla: each row's step taken by the model's action, and
\* the draft, the session, its list and the browse after it matching the model's.
EXTENDS PromptHistory, PromptHistoryTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

Do(t) == CASE t.op = "older" -> Older
           [] t.op = "newer" -> Newer
           [] t.op = "type" -> Type(t.text)
           [] t.op = "move" -> Move
           [] t.op = "end" -> ToEnd
           [] t.op = "send" -> Send
           [] t.op = "escape" -> Escape
           [] t.op = "switch" -> Switch(t.session)
           [] OTHER -> FALSE

TraceInit == Init /\ session = Trace[1].session /\ row = 1
\* A row the model cannot take has no successor: TLC reports it as a deadlock (CHECK_DEADLOCK TRUE).
TraceStep == /\ row < Len(Trace)
             /\ row' = row + 1
             /\ Do(Trace[row + 1])
Done == row = Len(Trace) /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep \/ Done]_traceVars

TraceMatches == /\ draft = Trace[row].draft
                /\ session = Trace[row].session
                /\ H = Trace[row].hist
                /\ browsing = Trace[row].browsing
                /\ idx = Trace[row].idx
=============================================================================
