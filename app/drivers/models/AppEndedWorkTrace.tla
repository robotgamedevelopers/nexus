------------------------- MODULE AppEndedWorkTrace -------------------------
(* Binds AppEndedWork to the code: tests/ended_work_walk.cpp drives the real DriverSessionManager over a store in     *)
(* memory and a mock host whose process table it keeps, and records after each step what the session's stored record  *)
(* says (the mark, the notice's lines, what is beside it, whether it is in flight), what the manager follows, and     *)
(* which processes run. Each                                                                                          *)
(* record must be one step of the model, and the model's state the recorded one.                                      *)
EXTENDS AppEndedWork, AppEndedWorkTraceData, TLC, Sequences

\* Two choices the model leaves open are the walk's, and its record says which it made: the job a daemon started under,
\* and which jobs ignored SIGTERM (so what still runs). A step no choice explains is a deadlock.
VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "driver"  -> StartDriver
      [] r.op = "job"     -> StartJob(r.job) /\ (r.job \in Daemon => parent'[r.job] = r.parent)
      [] r.op = "exit"    -> JobExit(r.job)
      [] r.op = "tick"    -> Tick
      [] r.op = "end"     -> EndByNexus /\ run' = r.run
      [] r.op = "dies"    -> DriverDies /\ run' = r.run
      [] r.op = "stop"    -> Stop
      [] r.op = "crash"   -> Crash
      [] r.op = "restore" -> Restore
      [] r.op = "send"    -> Send
      [] r.op = "confirm" -> Confirm
      [] r.op = "release" -> Release
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ r.up = up
    /\ r.drv = drv
    /\ r.live = live
    /\ r.run = run
    /\ r.tracked = tracked
    /\ r.finished = finished
    /\ r.sw = sw
    /\ r.fact = fact
    /\ r.later = later
    /\ r.unk = unk
    /\ r.carried = carried
=============================================================================
