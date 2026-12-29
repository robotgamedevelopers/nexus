--------------------------- MODULE SignInRunTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real SignInRunner and  *)
(* SignInHub (app/tests/sign_in_run_walk.cpp writes it as                  *)
(* SignInRunTraceData.tla beside this module) is a behaviour of            *)
(* SignInRun.tla: each record is one step and the code's own state after   *)
(* it. A step the spec cannot take to that state is a deadlock.            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, SignInRunTraceData

VARIABLES next, flow, st, run, out, wait, never, there, signed, programs, i

S == INSTANCE SignInRun WITH Accounts <- {"a", "b"}, MaxFlow <- TraceMaxFlow, Fault <- "none"

Step(r) ==
    CASE r.op = "refuse" -> S!Refuse(r.a)
      [] r.op = "claim"  -> S!Claim(r.a)
      [] r.op = "cancel" -> S!Cancel(r.a)
      [] r.op = "expire" -> S!Expire(r.a)
      [] r.op = "in"     -> S!Finish(r.a, "in")
      [] r.op = "no"     -> S!Finish(r.a, "no")
      [] r.op = "hear"   -> S!Hear(r.a)
      [] OTHER           -> FALSE

Is(r) == flow' = r.flow /\ st' = r.st /\ run' = r.run /\ wait' = r.wait /\ signed' = r.signed

traceVars == <<next, flow, st, run, out, wait, never, there, signed, programs, i>>
TraceInit == S!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
OneProgram == S!OneProgram
NeverStuck == S!NeverStuck
LoginTold == S!LoginTold
=============================================================================
