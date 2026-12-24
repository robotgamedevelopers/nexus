--------------------------- MODULE BusHooksTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of app/bus/bus_hooks.h, driven *)
(* for real by app/bus/tests/bus_hooks_walk.cpp, is a behaviour of        *)
(* BusHooks.tla. The walk runs the real BusHooks, and applies each        *)
(* delivery through the real OutsideBridge::receive into the real         *)
(* BusEngine::receive_bridge, on a store it can make refuse a commit. Its *)
(* fake runner keeps the hook processes the supervisor starts; a crash    *)
(* drops the objects and their processes, opens them again on the same   *)
(* store, and configures every inbox afresh. After each step it writes    *)
(* the supervisor's state as BusHooks::view reads it back, and what v2    *)
(* applied as the bus's store holds it; the processes, the outside bus    *)
(* and the counts are the walk's own (the world).                          *)
(*                                                                         *)
(* Each record after the first must be one step of BusHooks's Next from  *)
(* the one before. Deadlock checking stays on: a step the spec cannot     *)
(* take (a refused delivery acknowledged, a restart before its backoff,   *)
(* a rehook on a refused inbox, a hook started beside another, a hook     *)
(* forgotten past its release wait) is a deadlock.                         *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, BusHooksTraceData

VARIABLES h, cur, stale, claimed, markOk, published, handling, acked, applied, now, released, wasted, crashes,
          storeFails, readdresses, tooOlds, markFlips, l

R == INSTANCE BusHooks WITH Inboxes <- TraceInboxes, Msgs <- TraceMsgs, InboxOf <- TraceInboxOf,
                            MaxTime <- TraceMaxTime, Retry <- TraceRetry, First <- TraceFirst, Cap <- TraceCap,
                            ReleaseWait <- TraceReleaseWait, MaxCrashes <- TraceMaxCrashes,
                            MaxStoreFails <- TraceMaxStoreFails, MaxReaddress <- TraceMaxReaddress,
                            MaxTooOld <- TraceMaxTooOld, MaxMarkFlips <- TraceMaxMarkFlips, Mode <- "ok"

traceVars == <<h, cur, stale, claimed, markOk, published, handling, acked, applied, now, released, wasted, crashes,
               storeFails, readdresses, tooOlds, markFlips, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ h = s.h /\ cur = s.cur /\ stale = s.stale /\ claimed = s.claimed /\ markOk = s.markOk
    /\ published = s.published /\ handling = s.handling /\ acked = s.acked /\ applied = s.applied /\ now = s.now
    /\ released = s.released /\ wasted = s.wasted /\ crashes = s.crashes /\ storeFails = s.storeFails
    /\ readdresses = s.readdresses /\ tooOlds = s.tooOlds /\ markFlips = s.markFlips

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ h' = s.h /\ cur' = s.cur /\ stale' = s.stale /\ claimed' = s.claimed /\ markOk' = s.markOk
    /\ published' = s.published /\ handling' = s.handling /\ acked' = s.acked /\ applied' = s.applied
    /\ now' = s.now /\ released' = s.released /\ wasted' = s.wasted /\ crashes' = s.crashes
    /\ storeFails' = s.storeFails /\ readdresses' = s.readdresses /\ tooOlds' = s.tooOlds
    /\ markFlips' = s.markFlips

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
InNothingLost == R!InNothingLost
OneHookPerInbox == R!OneHookPerInbox
KnowsItsHook == R!KnowsItsHook
BackoffKept == R!BackoffKept
RehookOnlyOnLiveHook == R!RehookOnlyOnLiveHook
NoHookOutlives == R!NoHookOutlives
\* The walk ends released, with everything published applied and acknowledged and no hook left running.
Drained == l = Len(Trace) =>
    /\ published = acked
    /\ released
    /\ \A i \in TraceInboxes : h[i].phase = "off" /\ ~cur[i] /\ stale[i] = 0
=============================================================================
