---------------------------- MODULE AppAttentionTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real code is a       *)
(* behaviour of AppAttention.tla. app/sync/tests/attention_walk.cpp drives      *)
(* app/sync/attention.h's AttentionDesk (the server) and one               *)
(* AttentionReporter per window over a fake link (its unapplied View        *)
(* actions, in order, kept across a drop) with a seeded walk, and writes   *)
(* AppAttentionTraceData.tla: Trace[1] the start, then each step's event and  *)
(* the code's state after it. Each step takes the action the record names; *)
(* Matches requires the spec's state to be the code's. A "frame" is the    *)
(* window asking its reporter with nothing changed: the spec stutters, so  *)
(* a View the code sent then is a mismatch (no report loops). A "sync" is  *)
(* the window stepping its AttentionNotifier on the server's state.        *)
(***************************************************************************)
EXTENDS AppAttention, AppAttentionTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "select"  -> Select(r.w, r.v)
      [] r.op = "deliver" -> Deliver(r.w)
      [] r.op = "event"   -> Event(r.s)
      [] r.op = "drop"    -> Drop(r.w)
      [] r.op = "relink"  -> Relink(r.w)
      [] r.op = "restart" -> Restart
      [] r.op = "sync"    -> Sync(r.w)
      [] r.op = "frame"   -> UNCHANGED vars
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ mark = r.mark
    /\ viewer = r.viewer
    /\ want = r.want
    /\ asked = r.asked
    /\ inbox = r.inbox
    /\ linked = r.linked
    /\ mseq = r.mseq
    /\ wrun = r.wrun
    /\ seen = r.seen
=============================================================================
