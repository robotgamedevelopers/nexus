----------------------- MODULE PromptAttachmentsTrace -----------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real                 *)
(* nexus::PromptAttachments is a behaviour of PromptAttachments.tla.       *)
(*                                                                         *)
(* tests/model/attachments_walk.cpp drives the attachments with a seeded   *)
(* random walk, standing in for the loads off the frame thread (each ends  *)
(* once, ready or failed, at a time drawn from the seed) and for the       *)
(* upload a send starts (received or failed), and writes                   *)
(* PromptAttachmentsTraceData.tla beside this module. It defines Trace:    *)
(* one record per step. Trace[1] is the start (op "init"); each later      *)
(* record is the step (op, its tab, its id and whether a load was ready)   *)
(* and the state after it: the list, the lock, and what is uploading and   *)
(* delivered.                                                              *)
(*                                                                         *)
(* Each step takes the action the record names. The invariant              *)
(* TraceMatches requires the spec's state to equal the code's; a step the  *)
(* spec cannot take is a deadlock.                                         *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, PromptAttachmentsTraceData

CONSTANTS Tabs, MaxPaste, Sizes, Budget

VARIABLES list, next, locked, inflight, uploading, delivered, gone, sizes, l

A == INSTANCE PromptAttachments

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches(k) ==
    LET s == Trace[k] IN
    /\ list = s.list
    /\ locked = s.locked
    /\ uploading = s.uploading
    /\ delivered = s.delivered

TraceMatches == Matches(l)

Step(s) ==
    CASE s.op = "paste"      -> A!Paste(s.tab, s.size)
      [] s.op = "refused"    -> A!PasteRefused
      [] s.op = "load"       -> A!Load(s.id, s.ok)
      [] s.op = "remove"     -> A!Remove(s.id)
      [] s.op = "lock"       -> A!Lock
      [] s.op = "unlock"     -> A!Unlock
      [] s.op = "send"       -> A!Send(s.tab)
      [] s.op = "uploadok"   -> A!UploadOk
      [] s.op = "uploadfail" -> A!UploadFail
      [] OTHER               -> FALSE

traceVars == <<list, next, locked, inflight, uploading, delivered, gone, sizes, l>>

TraceInit == l = 1 /\ A!Init

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

AttachmentsSpec == A!Spec
TypeOK == A!TypeOK
OnlyReadySent == A!OnlyReadySent
Conserved == A!Conserved
InPasteOrder == A!InPasteOrder
WithinBudget == A!WithinBudget
StagesOnlyUnlocked == A!StagesOnlyUnlocked

=============================================================================
