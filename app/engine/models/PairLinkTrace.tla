----------------------------- MODULE PairLinkTrace -----------------------------
\* One walk of the real two ends (PairLinkTraceData.tla, written by app/tests/pair_link_walk) as a behaviour of
\* PairLink.tla. Deadlock checking stays on: a step the spec cannot take is a deadlock.
EXTENDS Naturals, Sequences, PairLinkTraceData

VARIABLES sUp, sAsked, sGen, wUp, wGen, toS, toW, ends, mixed, at

P == INSTANCE PairLink WITH MaxEnds <- 1000, MaxQueue <- 1000, Fault <- "none"

here == <<sUp, sAsked, sGen, wUp, wGen, toS, toW, ends, mixed>>
TraceInit == at = 1 /\ P!Init /\ here = Trace[1]
TraceNext == at < Len(Trace) /\ at' = at + 1 /\ P!Next /\ here' = Trace[at + 1]
Done == at = Len(Trace) /\ UNCHANGED <<sUp, sAsked, sGen, wUp, wGen, toS, toW, ends, mixed, at>>
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_<<sUp, sAsked, sGen, wUp, wGen, toS, toW, ends, mixed, at>>
Took == P!Took
=============================================================================
