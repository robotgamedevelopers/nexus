------------------------- MODULE ScriptCommitTrace -------------------------
\* Binds ScriptCommit.tla to app/engine/script_commit.cpp: app/tests/script_commit_walk.cpp drives the real ScriptTx
\* and settle_script_outbox over a real store (in-memory files, reopened at a crash) and the real bus, and records what they hold
\* after every step.
EXTENDS ScriptCommit, ScriptCommitTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

\* A new world: the walk starts a fresh store and bus, so that it meets every step again.
Fresh ==
    /\ marked' = {} /\ outbox' = {} /\ seen' = {} /\ sent' = [s \in All |-> 0]
    /\ pc' = 0 /\ staged' = {} /\ owed' = "" /\ draining' = {} /\ cuts' = 0
    /\ gone' = FALSE /\ refused' = {}

Do(e) ==
    CASE e.op = "fresh"  -> Fresh
      [] e.op = "start"  -> Start
      [] e.op = "step"   -> Step
      [] e.op = "commit" -> Commit
      [] e.op = "cut"    -> Cut
      [] e.op = "send"   -> Send(e.s)
      [] e.op = "erase"  -> Erase
      [] e.op = "forget" -> Forget
      [] e.op = "leave"  -> Leave
      [] e.op = "crash"  -> Crash
      [] OTHER           -> FALSE

TraceInit == Init /\ cursor = 1

\* Stutters only at the end of Trace; run without -deadlock, so a step the model does not allow deadlocks at once.
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Do(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET e == Trace[cursor] IN
    /\ marked = e.marked
    /\ outbox = e.outbox
    /\ seen = e.seen
    /\ \A s \in All : sent[s] = e.sent[s]
    /\ pc = e.pc
    /\ staged = e.staged
    /\ draining = e.draining
    /\ refused = e.refused
=============================================================================
