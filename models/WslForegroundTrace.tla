-------------------------- MODULE WslForegroundTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the WSL2 foreground        *)
(* helper's life (src/wsl_foreground.h, WslForeground) is a behaviour of   *)
(* WslForeground.tla. The trace is written by                              *)
(* tests/model/wsl_foreground_walk.cpp (a seeded random walk) as           *)
(* WslForegroundTraceData.tla beside this module. Each record names the    *)
(* step and the state after it: the code's (off, starting or ready, the    *)
(* retry time reached, asking) and the walk's (the helper's pipes, by      *)
(* request id, and whether it said "ready"); a take names the request the  *)
(* answer the code took was for and the one it was asked for. Each step is *)
(* the spec's, by the branch that ends in the code's state; a step that no *)
(* branch takes there is a deadlock.                                       *)
(*                                                                         *)
(* The seam: the walk plays the I/O half (src/foreground.cpp Helper on     *)
(* Windows: the launch, the pipes, ending the helper at a deadline), the   *)
(* helper (wsl_foreground.h's script) and the clock.                       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, WslForegroundTraceData

VARIABLES state, retry, said, asking, inQ, outQ, nextAsk, launches, last, i

W == INSTANCE WslForeground WITH MaxAsks <- TraceMaxAsks, MaxLaunches <- Len(Trace), EndsLateHelper <- TRUE,
                                 AskWaitsReady <- TRUE

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "launch"     -> W!Launch
      [] r.op = "launchfail" -> W!LaunchFail
      [] r.op = "sayready"   -> W!SayReady
      [] r.op = "takeready"  -> W!TakeReady
      [] r.op = "ask"        -> W!Ask
      [] r.op = "serve"      -> W!Serve
      [] r.op = "take"       -> W!Take
      [] r.op = "overdue"    -> W!Overdue
      [] r.op = "tick"       -> W!Tick
      [] OTHER               -> FALSE

\* The state is the code's in record r.
Is(r) ==
    /\ state = r.state /\ retry = r.retry /\ said = r.said /\ asking = r.asking /\ inQ = r.inQ /\ outQ = r.outQ

IsNext(r) ==
    /\ state' = r.state /\ retry' = r.retry /\ said' = r.said /\ asking' = r.asking /\ inQ' = r.inQ /\ outQ' = r.outQ
    /\ (r.op = "take" => last'.got = r.got /\ last'.wanted = r.wanted)

TraceMatches == Is(Trace[i])

traceVars == <<state, retry, said, asking, inQ, outQ, nextAsk, launches, last, i>>

TraceInit == W!Init /\ i = 1

\* The spec's step, by the one of its branches that ends in the code's state: a step none of whose branches does is a
\* deadlock.
TraceNext == i < Len(Trace) /\ Step(Trace[i + 1]) /\ IsNext(Trace[i + 1]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == W!TypeOK
AnswerIsAsked == W!AnswerIsAsked
AskOnlyReady == W!AskOnlyReady
OffHoldsNothing == W!OffHoldsNothing
=============================================================================
