---------------------------- MODULE HookCallsTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the C++ HookCallLedger     *)
(* (app/drivers/hook_calls.h: begin_launch, end_launch, receive, answer)   *)
(* (and HookLaunchNumbers, the manager's counter; a ledger replaced whole *)
(* at "clear", as clear_session_context replaces it) is a behaviour of   *)
(* HookCalls.tla. The trace is written by                *)
(* app/drivers/tests/hook_calls_walk.cpp as HookCallsTraceData.tla. Each   *)
(* record names the step and the ledger's own state after it (its launch,  *)
(* whether it runs, its pending and answered ids, and what the answer did); *)
(* TraceMatches requires the spec's to equal the code's, and a step the    *)
(* spec cannot take is a deadlock.                                         *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run: the    *)
(* judgements in flight (the coordinator's jobs), which the walk keeps and *)
(* hands back in an order its seed picks.                                  *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, HookCallsTraceData

VARIABLES launch, count, inc, running, pending, answered, jobs, writes, last, i

M == INSTANCE HookCalls WITH Reqs <- TraceReqs, MaxLaunch <- TraceMaxLaunch, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "start"     -> M!Start
      [] r.op = "end"       -> M!End
      [] r.op = "receive"   -> M!Receive(r.req)
      [] r.op = "duplicate" -> M!Duplicate(r.req)
      [] r.op = "clear"     -> M!Clear
      [] r.op = "judge"     -> M!Judge(r.l, r.k, r.req)
      [] OTHER              -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ launch = r.launch
             /\ running = r.running
             /\ {c[2] : c \in {d \in pending : d[1] = launch}} = r.pending
             /\ pending = {<<launch, x>> : x \in r.pending}
             /\ {c[2] : c \in answered} = r.answered
             /\ last = r.last

traceVars == <<launch, count, inc, running, pending, answered, jobs, writes, last, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
OnlyToAsker == M!OnlyToAsker
AtMostOnce == M!AtMostOnce
AnsweredLeavesPending == M!AnsweredLeavesPending
PendingHasJudgement == M!PendingHasJudgement
PendingIsCurrent == M!PendingIsCurrent
NumberIsIdentity == M!NumberIsIdentity
=============================================================================
