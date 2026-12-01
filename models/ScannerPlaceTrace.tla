------------------------- MODULE ScannerPlaceTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real scanner place   *)
(* (src/scanner_place.h: scannerSpot, tailOrder and ScannerGlide, as       *)
(* src/view.cpp drives them once a round) is a behaviour of                *)
(* ScannerPlace.tla.                                                       *)
(*                                                                         *)
(* tests/model/scanner_place_walk.cpp drives the code with a seeded random *)
(* walk on made-up time and writes ScannerPlaceTraceData.tla beside this   *)
(* module. It defines Trace: one record per step of the walk, the state    *)
(* after it: queued, sending, held, marks and reduced from the walk's      *)
(* world, and spot, left (the frames of the glide still to come, from      *)
(* ScannerGlide::gliding and progress) and tail (tailOrder) from the code; *)
(* fresh says a round was the last step.                                   *)
(*                                                                         *)
(* Each record after the first must be one step of ScannerPlace's Next     *)
(* from the one before, or no change at all. Every safety property of      *)
(* ScannerPlace is checked on the trace.                                   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, ScannerPlaceTraceData

CONSTANTS MaxQueued, Frames

VARIABLES queued, sending, held, marks, reduced, spot, left, tail, fresh, l

S == INSTANCE ScannerPlace

specVars == <<queued, sending, held, marks, reduced, spot, left, tail, fresh>>
traceVars == <<queued, sending, held, marks, reduced, spot, left, tail, fresh, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ queued = s.queued
    /\ sending = s.sending
    /\ held = s.held
    /\ marks = s.marks
    /\ reduced = s.reduced
    /\ spot = s.spot
    /\ left = s.left
    /\ tail = s.tail
    /\ fresh = s.fresh

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ queued' = s.queued
    /\ sending' = s.sending
    /\ held' = s.held
    /\ marks' = s.marks
    /\ reduced' = s.reduced
    /\ spot' = s.spot
    /\ left' = s.left
    /\ tail' = s.tail
    /\ fresh' = s.fresh

\* The walk starts where the spec does: nothing after the transcript, the scanner at the end.
TraceInit == l = 1 /\ S!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ S!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
OneScanner == S!OneScanner
BubblesInOrder == S!BubblesInOrder
AboveUnread == S!AboveUnread
HeldNeverMoves == S!HeldNeverMoves
GlideStarts == S!GlideStarts
GlideSteps == S!GlideSteps
GlideRests == S!GlideRests
ReducedAtOnce == S!ReducedAtOnce
=============================================================================
