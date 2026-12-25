-------------------------- MODULE AppModelLimitTrace --------------------------
(* A trace of the real session manager (AppModelLimitTraceData.tla, written by app/drivers/tests/model_limit_walk.cpp) *)
(* is a behaviour of AppModelLimit.tla. Each record names the step and what the manager holds after it.               *)
EXTENDS Naturals, Sequences, AppModelLimitTraceData

VARIABLES open, doomed, waiting, stopped, down, req, q, limited, owed, i

M == INSTANCE AppModelLimit WITH MaxQueue <- 3, Fault <- "none"

Step(op) ==
    CASE op = "person"  -> M!Send("person")
      [] op = "peer"    -> M!Send("peer")
      [] op = "answer"  -> M!Answer
      [] op = "limit"   -> M!Limit("model")
      [] op = "alimit"  -> M!Limit("account")
      [] op = "choose"  -> M!Choose("model", FALSE)
      [] op = "move"    -> M!Choose("account", FALSE)
      [] op = "left"    -> M!Left
      [] op = "stop"    -> M!Stop
      [] op = "endstop" -> M!EndStop
      [] OTHER          -> FALSE

traceVars == <<open, doomed, waiting, stopped, down, req, q, limited, owed, i>>
TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i].op) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

Matches == i > 1 => LET r == Trace[i - 1]
                    IN open = r.open /\ waiting = r.waiting /\ stopped = r.stopped /\ down = r.down /\ req = r.req /\ q = r.q
TypeOK == M!TypeOK
WaitingIsIdle == M!WaitingIsIdle
EndedForGood == M!EndedForGood
GoesOn == M!GoesOn
CutGoesOn == M!CutGoesOn
DownIsIdle == M!DownIsIdle
RequestKnown == M!RequestKnown
=============================================================================
