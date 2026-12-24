------------------------- MODULE EngineAppKeeperTrace -------------------------
\* A walk over the real AppKeeper (app/engine/app_keeper_walk.cpp) against the model, step by step.
EXTENDS EngineAppKeeper, EngineAppKeeperTraceData

VARIABLE cursor
allVars == <<cursor, vars>>

\* What a child says out of turn changes nothing.
Said(A) == IF ENABLED A THEN A ELSE did' = <<>> /\ UNCHANGED <<server, window, next, old, goal, asked, linked>>

Do(r) ==
    CASE r.op = "hello"          -> Said(Hello)
      [] r.op = "ready_server"   -> Said(ReadyServer)
      [] r.op = "ready_window"   -> Said(ReadyWindow)
      [] r.op = "handed_over"    -> Said(HandedOver)
      [] r.op = "handover_refused" -> Said(HandoverRefused)
      [] r.op = "lost_server"    -> LostServer
      [] r.op = "lost_window"    -> LostWindow
      [] r.op = "lost_next"      -> LostNext
      [] r.op = "lost_old"       -> LostOld
      [] r.op = "server_late"    -> ServerLate
      [] r.op = "window_late"    -> WindowLate
      [] r.op = "next_late"      -> NextLate
      [] r.op = "old_late"       -> OldLate
      [] r.op = "server_starts"  -> ServerStarts
      [] r.op = "window_starts"  -> WindowStarts
      [] r.op = "server_let_go"  -> ServerLetGo
      [] r.op = "restart"        -> Restart
      [] r.op = "quit_window"    -> QuitWindow
      [] r.op = "open_window"    -> OpenWindow
      [] r.op = "quit"           -> Quit
      [] OTHER                   -> FALSE

\* A new run of the program: the walk begins one when the last has quit.
Again ==
    /\ goal = "quit" /\ server = "none" /\ window = "none" /\ next = "none" /\ old = "none"
    /\ server' = "starting" /\ window' = "starting" /\ goal' = "run" /\ linked' = TRUE
    /\ did' = <<"start server", "start window">> /\ UNCHANGED <<next, old, asked>>

TraceInit == Init /\ cursor = 1
TraceNext == \/ cursor < Len(Trace) /\ cursor' = cursor + 1
                /\ (IF Trace[cursor'].op = "begin" THEN Again ELSE Do(Trace[cursor']))
             \/ cursor = Len(Trace) /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ server = r.server /\ window = r.window /\ next = r.next /\ old = r.old
    /\ goal = r.goal /\ asked = r.asked /\ linked = r.linked /\ did = r.did
=============================================================================
