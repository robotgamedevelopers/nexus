------------------------- MODULE EngineWindowHostTrace -------------------------
\* A walk over the real WindowHost (app/engine/window_host_walk.cpp), its state after every step, against the model.
EXTENDS EngineWindowHost, EngineWindowHostTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Do(r) ==
    CASE r.op = "lock"    -> SetLock(TRUE)
      [] r.op = "unlock"  -> SetLock(FALSE)
      [] r.op = "tab_a"   -> SetTab("a")
      [] r.op = "tab_bad" -> SetTab("bad")
      [] r.op = "edit_1"  -> Edit(1)
      [] r.op = "edit_2"  -> Edit(2)
      [] r.op = "break"   -> BreakScript
      [] r.op = "setting_good" -> SetSetting("good")
      [] r.op = "setting_bad"  -> SetSetting("bad")
      [] r.op = "paint"   -> Paint(TRUE)
      [] r.op = "paint_fails" -> Paint(FALSE)
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 0
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Do(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == cursor > 0 =>
    LET r == Trace[cursor] IN
    /\ op = r.op
    /\ calls = r.calls
    /\ drawn = r.drawn
    /\ cards = r.cards
    /\ shown = [kind |-> r.kind, tab |-> r.tab, live |-> r.live, line |-> r.line]
=============================================================================
