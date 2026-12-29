------------------------- MODULE LoginJournalTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real LoginHome over a  *)
(* real directory (tests/login_journal_walk.cpp writes it as               *)
(* LoginJournalTraceData.tla beside this module) is a behaviour of         *)
(* LoginJournal.tla. Each record is one change of the disk, or one of the  *)
(* walk's own events, with what lies on the disk after it: the account's   *)
(* login, the record and each stage. A step the spec cannot take to that   *)
(* state is a deadlock.                                                    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, LoginJournalTraceData

VARIABLES home, rec, stage, pc, at, cur, prior, rm, done, next, made, op, i

S == INSTANCE LoginJournal WITH MaxGrant <- TraceMaxGrant, MaxStage <- TraceMaxStage, Confirms <- TraceConfirms, Fault <- "none"

Step(r) ==
    CASE r.op = "begin"   -> S!Begin
      [] r.op = "publish" -> S!Publish \/ S!Approve
      [] r.op = "promote" -> S!Promote
      [] r.op = "forget"  -> S!Forget
      [] r.op = "rmstage" -> S!RmStage \/ S!Cancel
      [] r.op = "stage"   -> S!MakeStage
      [] r.op = "granted" -> S!Granted
      [] r.op = "asked"   -> S!Asked
      [] r.op = "unsure"  -> S!Unsure
      [] r.op = "end"     -> S!End /\ done = r.done
      [] r.op = "crash"   -> S!Crash
      [] r.op = "renew"   -> S!Renew
      [] OTHER            -> FALSE

\* The code never writes an absent record's fields: NoRec stands for it.
Is(r) == home' = r.home /\ rec' = r.rec /\ stage' = r.stage

traceVars == <<home, rec, stage, pc, at, cur, prior, rm, done, next, made, op, i>>
TraceInit == S!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
NoStageLeft == S!NoStageLeft
NoRecordLeft == S!NoRecordLeft
DoneIsThere == S!DoneIsThere
=============================================================================
