------------------------- MODULE EngineWindowKeysTrace -------------------------
\* A walk over the real WindowHost and WindowShell (app/engine/window_keys_walk.cpp), after every step, against the model.
EXTENDS EngineWindowKeys, EngineWindowKeysTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Do(r) ==
    CASE r.op \in {"open_" \o p : p \in Over}  -> \E p \in Over : r.op = "open_" \o p /\ OpenOver(p)
      [] r.op \in {"close_" \o p : p \in Over} -> \E p \in Over : r.op = "close_" \o p /\ CloseOver(p)
      [] r.op \in {"open_" \o m : m \in Menus} -> \E m \in Menus : r.op = "open_" \o m /\ OpenMenu(m)
      [] r.op = "close_menu"  -> CloseMenu
      [] r.op \in {"tab_" \o t : t \in Tabs}   -> \E t \in Tabs : r.op = "tab_" \o t /\ SetTab(t)
      [] r.op = "find_on"     -> SetFind(TRUE)
      [] r.op = "find_off"    -> SetFind(FALSE)
      [] r.op = "down"        -> Down(FALSE)
      [] r.op = "down_opens"  -> Down(TRUE)
      [] r.op = "repeat"      -> Repeat
      [] r.op = "up"          -> Up
      [] r.op = "text"        -> Text
      [] r.op = "compose"     -> Compose
      [] r.op = "compose_end" -> EndCompose
      [] r.op = "paste"       -> Paste
      [] r.op = "blur"        -> Blur
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 0
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Do(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

\* Every record was taken: a step the model has not would stop the walk short.
Taken == cursor < Len(Trace) => ENABLED Do(Trace[cursor + 1])
Matches == cursor > 0 =>
    LET r == Trace[cursor] IN op = r.op /\ to = r.to /\ Holder = r.holder
=============================================================================
