----------------------------- MODULE ToolAskTrace -----------------------------
\* A walk over the real ToolAsks (app/engine/tool_asks_walk.cpp), its state after every step, against the model.
EXTENDS ToolAsk, ToolAskTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Do(r) ==
    CASE r.op = "open"   -> Open
      [] r.op = "close"  -> Close
      [] r.op = "ask"    -> Ask
      [] r.op = "answer" -> Answer(r.n)
      [] OTHER           -> UNCHANGED vars

TraceInit == Init /\ cursor = 0
TraceNext == IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Do(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == cursor > 0 =>
    LET r == Trace[cursor] IN
    /\ turn = r.turn /\ asks = r.asks /\ (asking # 0) = r.open /\ got = r.got /\ dropped = r.dropped
=============================================================================
