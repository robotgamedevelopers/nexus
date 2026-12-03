------------------------- MODULE BusBodyStagingTrace -------------------------
\* Trace validation: TLC checks that one trace of the real decoder (src/server/bus_frame.h BusFrame) and of the real
\* putting in place (src/server/bus_attachment.h prepareBusBody) is a behaviour of BusBodyStaging.tla.
\* tests/model/bus_body_walk.cpp drives them with a seeded random walk: messages of random lengths on both sides of
\* kBusInlineBytes and of whole kBusStageBuffer buffers, with escapes, fed in chunks of random size that end anywhere
\* (inside an escape included), cut at random before they are acknowledged, put in place and replayed. It writes
\* BusBodyStagingTraceData.tla; each record is the step and the code's state after it: the frame's bytes in memory
\* and written to its staged file, whether it is staged and ended, and the size of what was put in place.
EXTENDS Integers, Sequences, BusBodyStagingTraceData, BusBodyStaging

VARIABLE l
traceVars == <<vars, l>>

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches(k) ==
    LET s == Trace[k] IN
    /\ n = s.n /\ held = s.held /\ written = s.written /\ spilled = s.spilled /\ ended = s.ended
    /\ placed = s.placed /\ acked = s.acked

TraceMatches == Matches(l)

Step(s) ==
    CASE s.op = "feed"  -> Feed(s.k)
      [] s.op = "end"   -> End
      [] s.op = "cut"   -> Cut
      [] s.op = "place" -> Place
      [] s.op = "ack"   -> Ack
      [] s.op = "next"  -> Next1(s.n)
      [] OTHER          -> FALSE

TraceInit == l = 1 /\ Fresh(Trace[1].n)
TraceNext == /\ l < Len(Trace)
             /\ l' = l + 1
             /\ Step(Trace[l + 1])
\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars
=============================================================================
