--------------------------- MODULE UiBundleTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real decisions on    *)
(* the client UI bundle (src/sync/ui_bundle.h: UiBundleLink::carries, as   *)
(* src/server/server.cpp stateOf asks it for each link, and                *)
(* UiBundleWindow::connected, got and checked, as src/client_bundle.cpp    *)
(* runs them) is a behaviour of UiBundle.tla.                              *)
(*                                                                         *)
(* tests/sync/ui_bundle_walk.cpp drives the code with a seeded random      *)
(* walk and writes UiBundleTraceData.tla beside this module: Trace, one    *)
(* record per step, the state after it, on MCUiBundle's instance (two     *)
(* windows, three bundles, the second window refusing bundle 3). base and  *)
(* refused are the window's decision's own, carry the server's link's.     *)
(* Each record after the first must be one step of UiBundle's Next from    *)
(* the one before, or no change at all.                                    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, UiBundleTraceData

VARIABLES srv, sends, takes, conn, local, hello, base, refused, carry, inflight, edited, l

TWindows == {1, 2}
TBundles == {1, 2, 3}
TValid == [w \in TWindows |-> IF w = 1 THEN TBundles ELSE {1, 2}]

\* No bundle is 0 in the trace: a number, so TLC compares it with the bundles.
D == INSTANCE UiBundle WITH Windows <- TWindows, Bundles <- TBundles, Valid <- TValid, None <- 0, Faults <- {}

specVars == <<srv, sends, takes, conn, local, hello, base, refused, carry, inflight, edited>>
traceVars == <<srv, sends, takes, conn, local, hello, base, refused, carry, inflight, edited, l>>

Is(k) ==
    LET t == Trace[k] IN
    /\ srv = t.srv
    /\ sends = t.sends
    /\ takes = t.takes
    /\ conn = t.conn
    /\ local = t.local
    /\ hello = t.hello
    /\ base = t.base
    /\ refused = t.refused
    /\ carry = t.carry
    /\ inflight = t.inflight
    /\ edited = t.edited

TraceMatches == Is(l)

Becomes(k) ==
    LET t == Trace[k] IN
    /\ srv' = t.srv
    /\ sends' = t.sends
    /\ takes' = t.takes
    /\ conn' = t.conn
    /\ local' = t.local
    /\ hello' = t.hello
    /\ base' = t.base
    /\ refused' = t.refused
    /\ carry' = t.carry
    /\ inflight' = t.inflight
    /\ edited' = t.edited

TraceInit == l = 1 /\ D!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ D!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == D!TypeOK
InSync == D!InSync
CarriesOnlyToTakers == D!CarriesOnlyToTakers
=============================================================================
