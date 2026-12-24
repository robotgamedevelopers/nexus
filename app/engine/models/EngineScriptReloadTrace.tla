----------------------- MODULE EngineScriptReloadTrace -----------------------
\* Binds EngineScriptReload to the code: app/tests/engine_script_reload_walk.cpp drives a real ScriptReloader
\* over a real StarlarkHost and a manual-executor AsyncJobCoordinator, and records the code's own state after
\* every step (EngineScriptReloadTraceData). TLC replays the steps in the model and checks Matches.
EXTENDS EngineScriptReload, EngineScriptReloadTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "edit"        -> Edit(r.tree)
      [] r.op = "request"     -> Request
      [] r.op = "poke"        -> Poke
      [] r.op = "worker_run"  -> WorkerRun
      [] r.op = "deliver"     -> Deliver
      [] r.op = "cancel"      -> JobFails
      [] r.op = "sync_reload" -> SyncReload
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1

\* Stutters only at the end of Trace: a step the model does not allow before the end deadlocks.
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Answered == Cardinality({r \in Requests : answerSaw[r] # Unanswered})

Matches ==
    LET r == Trace[cursor] IN
    /\ tree = r.tree
    /\ phase = r.phase
    /\ again = r.again
    /\ jobs = r.jobs
    /\ Cardinality(waitCur) = r.waitCur
    /\ Cardinality(waitNext) = r.waitNext
    /\ inForce = r.inForce
    /\ errorOf = r.errorOf
    /\ gen = r.gen
    /\ Answered = r.answered
=============================================================================
