----------------------------- MODULE TouchPanTrace -----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real nexus::TouchPan *)
(* (src/touch_pan.h) is a behaviour of TouchPan.tla.                       *)
(*                                                                         *)
(* tests/model/touch_pan_walk.cpp drives the pan with a seeded random walk *)
(* of fingers' presses, moves, lifts and cancels, a mouse's, frames and    *)
(* keys, and writes TouchPanTraceData.tla beside this module: the pointer  *)
(* ids (TraceFingers, TraceOthers) and Trace, one record per step: the     *)
(* event and its pointer, whether the window pans (pans), whether a move   *)
(* is past the slop from where its finger came down (far) and from where   *)
(* it last was (moved), the kinds of what the pan gave the window (out),   *)
(* and its phase and caught after it.                                      *)
(*                                                                         *)
(* Each step pins the spec's next state to the record and takes the       *)
(* action the record names. A step the spec cannot take to that state has *)
(* no successor, which TLC reports as a deadlock. TouchPan's invariants    *)
(* are checked on the trace as well.                                       *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, TouchPanTraceData

VARIABLES phase, caught, owner, out, was, act, l

P == INSTANCE TouchPan WITH Fingers <- TraceFingers, Others <- TraceOthers

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

\* The next state is the code's: its phase, whether a finger it caught is down, and what it gave the window.
Pin(s) == phase' = s.phase /\ caught' = s.caught /\ out' = s.out

\* The TouchPan action a record names, with its arguments.
Step(s) ==
    CASE s.op \in P!PointerKinds -> s.p \in P!Pointers /\ P!PointerWith("none", s.op, s.p, s.pans, s.far, s.moved)
      [] s.op = "frame"          -> P!Frame
      [] s.op = "key"            -> P!Key
      [] OTHER                   -> FALSE

traceVars == <<phase, caught, owner, out, was, act, l>>

TraceInit == l = 1 /\ P!Init

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Pin(Trace[l + 1])
    /\ Step(Trace[l + 1])

\* The end of the trace: stutter, so that a trace read to its end is no deadlock.
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == P!TypeOK
CaughtIdle == P!CaughtIdle
OnlyFingersPan == P!OnlyFingersPan
CancelBeforeBegin == P!CancelBeforeBegin
CancelOnlyToPan == P!CancelOnlyToPan
ChangeWhilePanning == P!ChangeWhilePanning
MomentumWhileCoasting == P!MomentumWhileCoasting
EndClosesAScroll == P!EndClosesAScroll
CatchStopsCoast == P!CatchStopsCoast
CaughtTakesItsFinger == P!CaughtTakesItsFinger
OthersPass == P!OthersPass
=============================================================================
