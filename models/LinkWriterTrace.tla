-------------------------- MODULE LinkWriterTrace --------------------------
\* tests/sync/link_writer_walk.cpp observes both copies of the window's
\* actions and the server's applied and durable counters at every step.
EXTENDS Integers, Sequences, LinkWriterTraceData
VARIABLES issued, applied, disk, writing, transport, retained, done, pos
L == INSTANCE LinkWriter WITH Limit <- Len(Trace)

ASSUME Len(Trace) > 1 /\ Trace[1].op = "init"

Matches(row) ==
    /\ issued = row.issued /\ applied = row.applied /\ disk = row.durable
    /\ writing = row.writing /\ transport = row.transport
    /\ issued - Len(retained) + 1 = row.first
    /\ retained = row.retained /\ done = row.done

TraceMatches == Matches(Trace[pos])
TypeOK == L!TypeOK
CanReplay == L!CanReplay
ExactlyOnce == L!ExactlyOnce
Settled == pos = Len(Trace) => (~writing /\ issued = disk /\ retained = <<>>)

Step(row) ==
    CASE row.op = "issue"    -> L!Issue
      [] row.op = "deliver"  -> L!Deliver(row.a, row.b)
      [] row.op = "submit"   -> L!Submit
      [] row.op = "complete" -> L!Complete
      [] row.op = "recover"  -> L!Recover(row.a)
      [] row.op = "ack"      -> L!AckWith(FALSE)
      [] row.op = "observe"  -> L!Observe(row.a)
      [] OTHER               -> FALSE

\* Give TLC local variables to bind in the terminal UNCHANGED step.
vars == <<issued, applied, disk, writing, transport, retained, done, pos>>
Init == L!Init /\ pos = 1
Next ==
    \/ /\ pos < Len(Trace) /\ pos' = pos + 1 /\ Step(Trace[pos'])
    \/ /\ pos = Len(Trace) /\ UNCHANGED vars
Spec == Init /\ [][Next]_vars
=============================================================================
