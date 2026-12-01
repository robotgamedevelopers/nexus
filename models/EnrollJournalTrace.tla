-------------------------- MODULE EnrollJournalTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real enrollment helper *)
(* (drivers/rpc/nexus_rpc/enroll.py: prepare, recover, sweep_stages,       *)
(* staging_directory, Login.poll and commit; Codex's staged_login and      *)
(* promote; account_runtime's store_receipt and remove_receipt_if_current) *)
(* is a behaviour of EnrollJournal.tla with no fault. The trace is written *)
(* by drivers/rpc/enroll_walk.py as EnrollJournalTraceData.tla. Each       *)
(* record names a step and the disk after it, read back as it lies: the    *)
(* account's login, the receipt, the journal record and every stage. A     *)
(* step the spec cannot take to that disk is a deadlock; the model's       *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam: the walk plays the runner (begin, and a kill: crash, planted  *)
(* between the walk's steps or before any of the helper's disk            *)
(* operations), the vendor's CLI (grant, its exit handed to Login.poll, or *)
(* cancel), a chat (renew, revoke) and the person (signout). Which disk    *)
(* operations the helper makes, and in what order, is the code's.          *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, EnrollJournalTraceData

VARIABLES home, receipt, pending, stage, pc, at, cur, prior, rm, next, made, op, i

J == INSTANCE EnrollJournal WITH MaxGrant <- TraceMaxGrant, MaxStage <- TraceMaxStage, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "begin"     -> J!Begin
      [] r.op = "promote"   -> J!Promote
      [] r.op = "receipt"   -> J!Receipt
      [] r.op = "forget"    -> J!Forget
      [] r.op = "rmstage"   -> J!RmStep
      [] r.op = "recovered" -> J!Recovered
      [] r.op = "stage"     -> J!MakeStage
      [] r.op = "grant"     -> J!Grant
      [] r.op = "cancel"    -> J!Cancel
      [] r.op = "publish"   -> J!Publish
      [] r.op = "refused"   -> J!Refused
      [] r.op = "end"       -> J!End
      [] r.op = "crash"     -> J!Crash
      [] r.op = "renew"     -> J!Renew
      [] r.op = "signout"   -> J!SignOut
      [] r.op = "revoke"    -> J!Revoke
      [] OTHER              -> FALSE

\* The disk after a step is the code's record r (held as the step is taken, so that a step the spec could take to
\* another disk does not go on).
IsNext(r) == home' = r.home /\ receipt' = r.receipt /\ pending' = r.pending /\ stage' = r.stage

\* The code's disk after record i - 1.
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             home = r.home /\ receipt = r.receipt /\ pending = r.pending /\ stage = r.stage

traceVars == <<home, receipt, pending, stage, pc, at, cur, prior, rm, next, made, op, i>>

TraceInit == J!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ IsNext(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == J!TypeOK
NoStageLeak == J!NoStageLeak
PendingResolved == J!PendingResolved
ReceiptTruthful == J!ReceiptTruthful
NeverOverwriteNewer == J!NeverOverwriteNewer
=============================================================================
