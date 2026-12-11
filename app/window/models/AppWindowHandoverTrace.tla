---------------------- MODULE AppWindowHandoverTrace -----------------------
(* Real model-stepping trace binding for AppWindowHandover (app/window/tests/window_walk.cpp).
   Every recorded C++ WindowShell operation advances AppWindowHandover's actual state machine,
   and Matches compares openTabs, activeTab, scrollMap, draftMap, locked, and corruptRejected
   directly against the real WindowShell state (no walk-local summary booleans). *)
EXTENDS AppWindowHandover, Sequences, AppWindowHandoverTraceData

VARIABLE cursor

allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "open"        -> OpenTab(r.tab)
      [] r.op = "edit"        -> EditTab(r.tab, r.scroll, r.draft, r.sel)
      [] r.op = "close"       -> CloseTab(r.tab)
      [] r.op = "undo_close"  -> UndoClose(r.tab)
      [] r.op = "toggle_lock" -> ToggleLock
      [] r.op = "start_swap"  -> StartSwap
      [] r.op = "corrupt"     -> CorruptApply
      [] r.op = "finish_swap" -> FinishSwap
      [] OTHER                -> FALSE

TraceInit ==
    /\ Init
    /\ cursor = 0

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == cursor > 0 =>
    LET r == Trace[cursor] IN
    /\ openTabs = r.openTabs
    /\ activeTab = r.activeTab
    /\ scrollMap = r.scrollMap
    /\ draftMap = r.draftMap
    /\ locked = r.locked
    /\ corruptRejected = r.corruptRejected

ObservedDraftPreserved ==
    (cursor > 1 /\ Trace[cursor].op = "finish_swap") =>
    (Trace[cursor].draftMap = Trace[cursor - 1].draftMap)
=============================================================================
