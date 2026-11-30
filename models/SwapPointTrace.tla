--------------------------- MODULE SwapPointTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the server's own swap    *)
(* point decision (src/server/swap.h swapPointRefusal over a SwapPoint as  *)
(* Server::swapPoint fills it, then swapVerdict) is a behaviour of         *)
(* SwapPoint.tla.                                                          *)
(*                                                                         *)
(* tests/server/swap_point_walk drives the two decisions with a seeded     *)
(* random walk of what a server asked to swap holds from round to round,  *)
(* and writes SwapPointTraceData.tla beside this module: one record per    *)
(* step, the state after it. Each record after the first must be one step  *)
(* of SwapPoint's Next from the one before, or no change at all (a         *)
(* deadlock otherwise).                                                    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, SwapPointTraceData

CONSTANTS Bug

VARIABLES asked, late, blocks, stopping, srv, dropped, overridden, l

S == INSTANCE SwapPoint

specVars == <<asked, late, blocks, stopping, srv, dropped, overridden>>
traceVars == <<asked, late, blocks, stopping, srv, dropped, overridden, l>>

Is(k) ==
    LET r == Trace[k] IN
    /\ asked = r.asked /\ late = r.late /\ blocks = r.blocks /\ stopping = r.stopping /\ srv = r.srv
    /\ dropped = r.dropped /\ overridden = r.overridden

Becomes(k) ==
    LET r == Trace[k] IN
    /\ asked' = r.asked /\ late' = r.late /\ blocks' = r.blocks /\ stopping' = r.stopping /\ srv' = r.srv
    /\ dropped' = r.dropped /\ overridden' = r.overridden

TraceMatches == Is(l)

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
ExecDropsNothing == S!ExecDropsNothing
StopWins == S!StopWins

=============================================================================
