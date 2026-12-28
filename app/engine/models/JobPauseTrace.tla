---------------------------- MODULE JobPauseTrace ----------------------------
(* Binds JobPause to the code: tests/job_pause_walk.cpp drives real jobs of the real AsyncJobCoordinator with a real   *)
(* JobPause each, on one thread, so an end is the model's two writes together and a look its three steps. After each end or  *)
(* look the job must be timed out exactly when the model's is.                                                          *)
EXTENDS JobPause, JobPauseTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

\* The job is timed out and the walk submits the next, with a pause of its own; its clock starts again.
NewJob ==
    /\ dead
    /\ clock' = 0 /\ own' = 0
    /\ flag' = FALSE /\ total' = 0 /\ since' = 0
    /\ work' = "working"
    /\ look' = "idle" /\ at' = 0 /\ ownAt' = 0
    /\ dead' = FALSE

Step(r) ==
    CASE r.op = "tick"       -> Tick
      [] r.op = "begin"      -> Begin
      [] r.op = "end_first"  -> EndFirst
      [] r.op = "end_second" -> EndSecond
      [] r.op = "take_time"  -> TakeTime
      [] r.op = "read_flag"  -> ReadFlag
      [] r.op = "read_total" -> ReadTotal
      [] r.op = "new_job"    -> NewJob
      [] OTHER               -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

\* `seen`: the code can be asked here (the look is over). Then the job is timed out in both or in neither.
Matches == LET r == Trace[cursor] IN r.seen => look = "idle" /\ dead = r.dead
=============================================================================
