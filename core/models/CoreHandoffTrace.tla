--------------------------- MODULE CoreHandoffTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real handoff code is a  *)
(* behaviour of CoreHandoff.tla (Mode "right"). core/tests/handoff_walk.cpp *)
(* runs platform/handoff.h (the frame, the object names, settle and take)   *)
(* over a fake of the OS in a seeded walk and writes CoreHandoffTraceData:  *)
(* Trace[1] the start, then one record per step, the receiver's take as     *)
(* its four calls (open, claim, dup, ack) with the sender's settles and the *)
(* receiver's death between them, each with what the fake OS holds after   *)
(* it. Each record takes the action it names; Matches requires the spec's  *)
(* state to be the walk's.                                                 *)
(* What the trace does not reach: the Windows calls and the threadpool wait *)
(* (win32.cpp), which core_local_test exercises on Windows.                 *)
(***************************************************************************)
EXTENDS CoreHandoff, CoreHandoffTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "stage"  -> Stage(r.s)
      [] r.op = "open"   -> RecvOpen(r.f, r.t)
      [] r.op = "claim"  -> RecvClaim
      [] r.op = "dup"    -> RecvDup
      [] r.op = "ack"    -> RecvAck
      [] r.op = "die"    -> Die
      [] r.op = "settle" -> Settle(r.n, r.d)
      [] OTHER           -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET r == Trace[cursor] IN
      /\ table = r.table
      /\ phase = r.phase
      /\ claim = r.claim
      /\ acked = r.acked
      /\ closes = r.closes
      /\ rx.st = r.rxst
      /\ alive = r.alive
================================================================================
