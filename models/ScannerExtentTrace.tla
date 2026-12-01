------------------------- MODULE ScannerExtentTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real                 *)
(* nexus::ScannerExtent and ScannerSweep::head (src/scanner_glow.h) is a   *)
(* behaviour of ScannerExtent.tla.                                         *)
(*                                                                         *)
(* tests/model/scanner_walk.cpp draws the sweep at 60 Hz as src/view.cpp   *)
(* does, agents coming and going at frames drawn from the seed, and writes *)
(* ScannerExtentTraceData.tla beside this module. Each record is the step  *)
(* (op: init, change or tick) and the state after it: the count, and the   *)
(* extent and the head in hundredths of a lamp, rounded.                   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, ScannerExtentTraceData

CONSTANTS MaxLamps, Unit, Cycle, Turn, Glide, MaxStep

VARIABLES count, ext, head, frame, since, l

A == INSTANCE ScannerExtent

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches(k) ==
    LET s == Trace[k] IN
    /\ count = s.count
    /\ ext = s.ext
    /\ head = s.head

TraceMatches == Matches(l)

Step(s) ==
    CASE s.op = "change" -> A!Change(s.count)
      [] s.op = "tick"   -> A!TickTo(s.ext, s.head)
      [] OTHER           -> FALSE

traceVars == <<count, ext, head, frame, since, l>>

TraceInit == l = 1 /\ A!Init /\ count = Trace[1].count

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
ChangeMovesNothing == A!ChangeMovesNothing
ExtentSmooth == A!ExtentSmooth

=============================================================================
