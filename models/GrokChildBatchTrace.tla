------------------------- MODULE GrokChildBatchTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real rpc driver's Grok *)
(* child batch (drivers/rpc/nexus_rpc/grok_batch.py: GrokBatchRunner's     *)
(* nexus_child_batch tool, its children's ends, end with turn_end and      *)
(* host_end, and the ledger: save_ledger, attach_ledger, restore, the      *)
(* sweep) is a behaviour of GrokChildBatch.tla. The trace is written by    *)
(* drivers/rpc/grok_batch_walk.py as GrokChildBatchTraceData.tla beside    *)
(* this module. Each record names the step and the state after it;         *)
(* TraceMatches requires the spec's to equal the code's, and a step the    *)
(* spec cannot take is a deadlock. The model's invariants are checked on   *)
(* the trace.                                                              *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - the children: an injected executor per task, whose end (a result, a   *)
(*   failure) the walk decides; `procs` is the walk's truth of which run,  *)
(*   and of which outlive a crash;                                         *)
(* - the crash: the walk stops the runner writing (a dead process writes   *)
(*   nothing) and drops it; the next driver is a new runner on the same    *)
(*   account home, bound to the conversation (attach_ledger), whose sweep  *)
(*   of left children is the walk's;                                       *)
(* - the AI: its submits, cancels and reads (status, whose task lines the  *)
(*   walk parses into `read`); the turn's ends are the driver's helpers.   *)
(* The code's reasons are mapped to the model's (the walk's why_of).       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, GrokChildBatchTraceData

VARIABLES up, mem, why, cause, queue, stopped, seq, issued, reused, procs, disk, submitted, read, readOf, subs,
          restarts, ended, i

M == INSTANCE GrokChildBatch WITH Tasks <- TraceTasks, Cap <- TraceCap, MaxSubmits <- TraceMaxSubmits,
                                  MaxRestarts <- TraceMaxRestarts, ParentShape <- "full", ChildShape <- "full"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "submit"  -> M!Submit(r.a)
      [] r.op = "bad"     -> M!SubmitBad(r.a)
      [] r.op = "again"   -> M!SubmitAgain(r.a)
      [] r.op = "wait"    -> M!Wait(r.a)
      [] r.op = "finish"  -> M!Finish(r.a)
      [] r.op = "refuse"  -> M!RefuseWith(r.a, "full")
      [] r.op = "stopped" -> M!ChildEnd(r.a, "cancelled")
      [] r.op = "cancel"  -> M!Cancel(r.a)
      [] r.op = "end"     -> M!End(r.a)
      [] r.op = "crash"   -> M!Crash /\ procs' = r.procs
      [] r.op = "boot"    -> M!BootWith(TRUE, TRUE)
      [] r.op = "read"    -> M!Read
      [] OTHER            -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ up = r.up /\ mem = r.mem /\ why = r.why /\ queue = r.queue /\ stopped = r.stopped /\ seq = r.seq
             /\ procs = r.procs /\ read = r.read

traceVars == <<up, mem, why, cause, queue, stopped, seq, issued, reused, procs, disk, submitted, read, readOf, subs,
               restarts, ended, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec and its invariants, checked on the trace.
GrokChildBatchSpec == M!Spec
TypeOK == M!TypeOK
NoSilentLoss == M!NoSilentLoss
RefusedReported == M!RefusedReported
ReasonIsCause == M!ReasonIsCause
NoDuplicateIds == M!NoDuplicateIds
CapacityRespected == M!CapacityRespected
StoppedNoRefill == M!StoppedNoRefill
QueueIsQueued == M!QueueIsQueued
NoOrphanChild == M!NoOrphanChild
WorkersCanRun == M!WorkersCanRun
FinishedOnlyOnEndTurn == M!FinishedOnlyOnEndTurn
=============================================================================
