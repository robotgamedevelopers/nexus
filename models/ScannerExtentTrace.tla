------------------------- MODULE ScannerExtentTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real                 *)
(* nexus::ScannerPips, ScannerExtent and ScannerSweep::head                *)
(* (src/scanner_glow.h) is a behaviour of ScannerExtent.tla.               *)
(*                                                                         *)
(* tests/model/scanner_walk.cpp draws the sweep at 60 Hz as src/view.cpp   *)
(* does, agents coming and going (blips among them) at frames drawn from   *)
(* the seed, and writes ScannerExtentTraceData.tla beside this module.     *)
(* Each record is the step (op: init, tick, show or see) and the state     *)
(* after it: the agents seen, the pips shown, and the extent and the head  *)
(* in hundredths of a lamp, rounded.                                       *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, ScannerExtentTraceData

CONSTANTS MaxLamps, Unit, Cycle, Turn, Glide, MaxStep, Hold

VARIABLES raw, above, count, ext, head, frame, since, l

A == INSTANCE ScannerExtent

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches(k) ==
    LET s == Trace[k] IN
    /\ raw = s.raw
    /\ count = s.count
    /\ ext = s.ext
    /\ head = s.head

TraceMatches == Matches(l)

Step(s) ==
    CASE s.op = "see"  -> A!See(s.raw) /\ count' = s.count
      [] s.op = "show" -> A!Show /\ count' = s.count
      [] s.op = "tick" -> A!TickTo(s.ext, s.head)
      [] OTHER         -> FALSE

traceVars == <<raw, above, count, ext, head, frame, since, l>>

TraceInit == l = 1 /\ A!Init /\ raw = Trace[1].raw

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == A!TypeOK
HeadInRange == A!HeadInRange
TurnsAtLastLamp == A!TurnsAtLastLamp
PipsLasted == A!PipsLasted
ChangeMovesNothing == A!ChangeMovesNothing
ExtentSmooth == A!ExtentSmooth

=============================================================================
