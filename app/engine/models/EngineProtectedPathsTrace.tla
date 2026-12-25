---------------------- MODULE EngineProtectedPathsTrace ----------------------
(* tests/engine_protected_paths_walk.cpp: ProtectedProject over a real .git/hooks, read from the disk after each step. *)
EXTENDS EngineProtectedPaths, EngineProtectedPathsTraceData, TLC

VARIABLE cursor
Step(e) ==
    CASE e.op = "enter" -> Enter(e.run)
      [] e.op = "leave" -> Leave(e.run)
      [] e.op = "stopped" -> Stopped(e.run)
      [] e.op = "change" -> Change(e.run, e.file)
      [] OTHER -> FALSE
TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) ELSE UNCHANGED <<cursor, vars>>
TraceSpec == TraceInit /\ [][TraceNext]_<<cursor, vars>>
Matches == file = Trace[cursor].file /\ said = Trace[cursor].said
=============================================================================
