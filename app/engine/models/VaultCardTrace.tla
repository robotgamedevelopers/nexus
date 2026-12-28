---------------------------- MODULE VaultCardTrace ----------------------------
\* A walk over the real window and server engines (app/tests/engine_vault_card_walk.cpp), what the window's shell and its
\* secrets hold after every step, against the model.
EXTENDS VaultCard, VaultCardTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Do(r) ==
    CASE r.op = "beat"         -> Beat
      [] r.op = "open_names"   -> Open("names")
      [] r.op = "open_show"    -> Open("show")
      [] r.op = "open_missing" -> Open("missing")
      [] r.op = "open_set"     -> Open("set")
      [] r.op = "open_taken"   -> Open("taken")
      [] r.op = "save"         -> Save
      [] r.op = "dismiss"      -> Dismiss
      [] r.op = "ask"          -> AskComes
      [] r.op = "tab"          -> SetTab(TRUE)
      [] r.op = "tab_away"     -> SetTab(FALSE)
      [] r.op = "lock"         -> SetLock(TRUE)
      [] r.op = "unlock"       -> SetLock(FALSE)
      [] OTHER                 -> FALSE

TraceInit == Init /\ cursor = 0
TraceNext == IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Do(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

\* A value is held by the page that shows it, and by no other.
Matches == cursor > 0 =>
    LET r == Trace[cursor] IN
    /\ op = r.op /\ page = r.page /\ card = r.card /\ dialog = r.dialog /\ ask = r.ask
    /\ r.value = (page = "read")
    /\ dialog = "page" => held = r.held
=============================================================================
