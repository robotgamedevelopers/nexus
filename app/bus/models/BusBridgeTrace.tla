--------------------------- MODULE BusBridgeTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of app/bus/bridge.h, driven    *)
(* for real by app/bus/tests/bridge_walk.cpp, is a behaviour of           *)
(* BusBridge.tla. The walk runs the real OutsideBridge and BusEngine on   *)
(* memory stores: sends to an outside name go through BusEngine::send and *)
(* its relay hook into the bridge's outbox; attempts are ended Relayed,  *)
(* NotStarted, Refused or Unknown by a fake transport that appends to a   *)
(* fake outside                                                           *)
(* bus (which applies every append); inbound mail reaches the real       *)
(* BusEngine::receive_bridge through OutsideBridge::receive; a crash      *)
(* drops both objects and opens them again on the same stores, and the   *)
(* new bridge recovers (OutsideBridge::recover). After each              *)
(* step it writes the state it reads back from those objects: the        *)
(* outbox from the bridge's store, what v2 applied from the bus's store,  *)
(* the attempts v2 watches from the bridge's memory.                      *)
(*                                                                         *)
(* Each record after the first must be one step of BusBridge's Next from  *)
(* the one before. Deadlock checking stays on: a step the spec cannot     *)
(* take (a key recorded before its relay, a message appended twice, a    *)
(* message acknowledged and never applied) is a deadlock.                  *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, BusBridgeTraceData

VARIABLES accepted, refused, outbox, attempt, strays, outApplied, published, handling, acked, inApplied, up, crashes,
          outages, l

R == INSTANCE BusBridge WITH Out <- TraceOut, InMsgs <- TraceInMsgs, InboxOf <- TraceInboxOf, IdOf <- TraceIdOf,
                             MaxCrashes <- TraceMaxCrashes, MaxOutages <- TraceMaxOutages, Mode <- "ok"

traceVars == <<accepted, refused, outbox, attempt, strays, outApplied, published, handling, acked, inApplied, up, crashes,
               outages, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ accepted = s.accepted /\ refused = s.refused /\ outbox = s.outbox /\ attempt = s.attempt /\ strays = s.strays
    /\ outApplied = s.outApplied /\ published = s.published /\ handling = s.handling /\ acked = s.acked
    /\ inApplied = s.inApplied /\ up = s.up /\ crashes = s.crashes /\ outages = s.outages

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ accepted' = s.accepted /\ refused' = s.refused /\ outbox' = s.outbox /\ attempt' = s.attempt /\ strays' = s.strays
    /\ outApplied' = s.outApplied /\ published' = s.published /\ handling' = s.handling /\ acked' = s.acked
    /\ inApplied' = s.inApplied /\ up' = s.up /\ crashes' = s.crashes /\ outages' = s.outages

TraceInit == l = 1 /\ R!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ R!Next
    /\ Becomes(l + 1)

\* The end of the trace: stutter, so that a trace read to its end is no deadlock.
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == R!TypeOK
NothingLost == R!NothingLost
AppliedOnce == R!AppliedOnce
RecordedAfterRelay == R!RecordedAfterRelay
WatchedIsSending == R!WatchedIsSending
RefusedStaysNotSent == R!RefusedStaysNotSent
OnePerSender == R!OnePerSender
\* The walk ends with the bus up and everything drained: every accepted message settled (relayed, unknown or not sent),
\* every published one applied and acknowledged.
Drained == l = Len(Trace) =>
    /\ \A o \in accepted : outbox[o] \in {"relayed", "unknown", "not_sent"}
    /\ published = acked
=============================================================================
