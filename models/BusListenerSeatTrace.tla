------------------------ MODULE BusListenerSeatTrace ------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of one AI's sessions, their   *)
(* drivers and its bus listener (src/server/bus_listener_seat.h            *)
(* takesListener, listenerRetires, as Drivers asks them) is a behaviour of *)
(* BusListenerSeat.tla. The trace is written by                            *)
(* tests/model/bus_listener_seat_walk.cpp as BusListenerSeatTraceData.tla  *)
(* beside this module. Each record names the step and the code's state     *)
(* after it; "settled" says the code has no retire left, and the spec must *)
(* have none either. A step that no branch takes is a deadlock.            *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, BusListenerSeatTraceData

VARIABLES open, nextId, drv, busy, l

S == INSTANCE BusListenerSeat WITH MaxId <- TraceMaxId, Bug <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "make"    -> S!Make
      [] r.op = "start"   -> S!Start(r.arg)
      [] r.op = "begin"   -> S!Begin(r.arg)
      [] r.op = "finish"  -> S!Finish(r.arg)
      [] r.op = "exit"    -> S!Exit(r.arg)
      [] r.op = "close"   -> S!Close(r.arg)
      [] r.op = "retire"  -> S!Retire(r.arg)
      [] r.op = "settled" -> (\A s \in S!Ids : ~ENABLED S!Retire(s)) /\ UNCHANGED <<open, nextId, drv, busy>>
      [] OTHER            -> FALSE

\* The state is the code's in record r.
Is(r) == open = r.open /\ nextId = r.nextId /\ drv = r.drv /\ busy = r.busy

IsNext(r) == open' = r.open /\ nextId' = r.nextId /\ drv' = r.drv /\ busy' = r.busy

TraceMatches == Is(Trace[l])

traceVars == <<open, nextId, drv, busy, l>>

TraceInit == S!Init /\ l = 1

TraceNext == l < Len(Trace) /\ Step(Trace[l + 1]) /\ IsNext(Trace[l + 1]) /\ l' = l + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
AtMostOne == S!AtMostOne
OnlyContinuing == S!OnlyContinuing
StartsHolding == S!StartsHolding
=============================================================================
