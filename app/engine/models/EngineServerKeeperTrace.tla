----------------------- MODULE EngineServerKeeperTrace -----------------------
\* A walk over the real ServerKeeper (app/engine/server_keeper_walk.cpp) against the model, step by step.
EXTENDS EngineServerKeeper, EngineServerKeeperTraceData

VARIABLE cursor
allVars == <<cursor, vars>>

Do(r) ==
    CASE r.op = "app_comes"      -> AppComes
      [] r.op = "app_gone"       -> AppGone
      [] r.op = "window_speaks"  -> WindowSpeaks
      [] r.op = "link_ends"      -> LinkEnds
      [] r.op = "hello"          -> Hello
      [] r.op = "ready"          -> Ready
      [] r.op = "answers"        -> Answers
      [] r.op = "server_speaks"  -> ServerSpeaks
      [] r.op = "lost"           -> Lost
      [] r.op = "late"           -> Late
      [] r.op = "starts"         -> Starts
      [] r.op = "stop"           -> Stop
      [] OTHER                   -> FALSE

\* The walk begins a new keeper when the last has ended.
Again ==
    /\ stopping /\ server = "none"
    /\ server' = "starting" /\ app' = "none" /\ linked' = FALSE /\ mine' = 0 /\ gone' = 0
    /\ stopping' = FALSE /\ did' = <<"start">> /\ stale' = 0

TraceInit == Init /\ cursor = 1
TraceNext == \/ cursor < Len(Trace) /\ cursor' = cursor + 1
                /\ (IF Trace[cursor'].op = "begin" THEN Again ELSE Do(Trace[cursor']))
             \/ cursor = Len(Trace) /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ server = r.server /\ app = r.app /\ linked = r.linked /\ mine = r.mine /\ gone = r.gone
    /\ stopping = r.stopping /\ did = r.did
=============================================================================
