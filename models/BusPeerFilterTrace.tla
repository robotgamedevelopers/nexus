------------------------ MODULE BusPeerFilterTrace -------------------------
\* tests/model/bus_peer_trace.cpp drives the server's real roster classifier (BusGrants) and its two durable admission
\* paths. A decide step takes the code's own decision (Decided), so the properties judge the code, not the spec's rule;
\* the receipts, the retained envelopes and the store's records are then compared with the code's. The walk plays the
\* registry's replies and the order of offers and reads, and its decide calls BusGrants::sender, retainFilteredBus
\* and Hub::receiveBus as BusInbox::receive does (the seam: BusInbox itself is not run).
EXTENDS BusPeerFilter, BusPeerFilterData, Sequences
VARIABLE row
traceVars == <<vars, row>>
TraceInit == Init /\ row = 1
Apply(r) == CASE r.op = "offer" -> Offer(r.id)
              [] r.op = "lookup" -> Read(r.answer, r.fresh)
              [] r.op = "decide" -> Decided(r.decision)
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Apply(Trace[row'])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars
Matches == /\ receipts = Trace[row].receipts /\ stored = Trace[row].stored /\ filtered = Trace[row].filtered
           /\ decision = Trace[row].decision
           /\ (history = "ai") = Trace[row].known
           /\ Trace[row].shown = (IF history = "ai" THEN stored ELSE {})
=============================================================================
