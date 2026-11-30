--------------------------- MODULE BusRelayTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of server/bus_relay.h, driven   *)
(* for real by tests/server/bus_relay_walk (BusRelay with a fake nova-bus  *)
(* that counts what it appends, the store's notes kept across swaps, and   *)
(* the server's passes: a read of a driver's send, a pass telling the      *)
(* answers, a send ending, a swap at the relay's swap point, the driver    *)
(* ending), is a behaviour of BusRelay.tla. The walk writes                *)
(* BusRelayTraceData.tla: TraceNonces, and Trace, the state after each     *)
(* event in the order it happened.                                         *)
(*                                                                         *)
(* Each record after the first must be one step of BusRelay's Next from    *)
(* the one before. Deadlock checking stays on: a step the spec cannot take *)
(* (a nonce sent again, a receipt before nova-bus took the message, a swap *)
(* while a send runs or an answer waits) is a deadlock.                    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, BusRelayTraceData

VARIABLES asked, noted, known, runs, pend, appended, result, answer, told, driver, l

R == INSTANCE BusRelay WITH Nonces <- TraceNonces

traceVars == <<asked, noted, known, runs, pend, appended, result, answer, told, driver, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ asked = s.asked /\ noted = s.noted /\ known = s.known
    /\ runs = s.runs /\ pend = s.pend /\ appended = s.appended
    /\ result = s.result /\ answer = s.answer /\ told = s.told /\ driver = s.driver

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ asked' = s.asked /\ noted' = s.noted /\ known' = s.known
    /\ runs' = s.runs /\ pend' = s.pend /\ appended' = s.appended
    /\ result' = s.result /\ answer' = s.answer /\ told' = s.told /\ driver' = s.driver

TraceInit == l = 1 /\ R!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ R!Next
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == R!TypeOK
NeverTwice == R!NeverTwice
NoFalseReceipt == R!NoFalseReceipt
\* The walk ends with every send run out and every answer handed on: each nonce read is told.
Ends == l = Len(Trace) => asked \subseteq told
=============================================================================
