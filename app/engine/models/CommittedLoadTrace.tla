------------------------- MODULE CommittedLoadTrace -------------------------
\* Binds CommittedLoad.tla to app/engine/committed_definition.cpp: app/tests/committed_definition_walk.cpp drives the
\* real CommittedDefinitionLoader over the real WalledProcessRunner and AsyncJobCoordinator (manual executor, an
\* in-memory git), and records the loader's own state after every step.
EXTENDS CommittedLoad, CommittedLoadTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(e) ==
    CASE e.op = "load"   -> Load(e.s, e.outcome)
      [] e.op = "forget" -> Forget(e.s)
      [] e.op = "land"   -> Land(e.s, e.g, e.outcome)
      [] OTHER           -> FALSE

TraceInit == Init /\ cursor = 1

\* Stutters only at the end of Trace; run without -deadlock, so a step the model does not allow deadlocks at once.
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET e == Trace[cursor] IN
    /\ nextGen = e.nextGen
    /\ \A s \in Sessions :
        /\ gen[s] = e.gen[s]
        /\ phase[s] = e.phase[s]
        /\ inflight[s] = e.inflight[s]
        /\ runs[s] = e.runs[s]
        /\ stale[s] = e.stale[s]
        /\ finishes[s] = e.finishes[s]
=============================================================================
