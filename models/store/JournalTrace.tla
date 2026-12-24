---------------------------- MODULE JournalTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real Journal         *)
(* (src/store/journal.cpp, on MemFs) is a behaviour of Journal.tla, with   *)
(* the code's own header sizes, one unit per byte.                         *)
(*                                                                         *)
(* tests/store/journal_walk.cpp drives the code with a seeded random walk *)
(* and writes JournalTraceData.tla beside this module. It defines          *)
(*   TraceRecLens, TraceSnapLens: the lengths of the records and           *)
(*     snapshots the walk wrote, and                                       *)
(*   Trace: one record per step: each filesystem call the journal made     *)
(*     (op create, append, truncate, sync, syncdir, rename, remove, with   *)
(*     the file's name and, for append and truncate, the byte count; a     *)
(*     write to the log also carries lens, each record's length, as the    *)
(*     code writes every record since the last sync in one write), the     *)
(*     recovery's decision (op recover: k, s, cut), each crash (op crash:  *)
(*     which pending directory changes it kept, and each changed file's    *)
(*     fate), each sync that failed with an I/O error the process survived *)
(*     (op syncfail) and each cut after it that failed too (op cutfail),  *)
(*     each end of the process with no crash (op exit),                    *)
(*     each side file written before a cut (op aside), each damaged byte  *)
(*     of the log under --rot (op rot: its offset, 1-based) and           *)
(*     each acknowledgement (op ack: the record number); and              *)
(*     after each, the size of every file in the journal's directory and   *)
(*     the highest number acknowledged. Trace[1] is the journal just made  *)
(*     (op init).                                                          *)
(*                                                                         *)
(* Each step takes the Journal action the record names, with its          *)
(* arguments; TraceMatches requires the files' sizes, the recovery's       *)
(* decision and the acknowledgements to be the code's. A step the spec    *)
(* cannot take has no successor: TLC reports a deadlock. Every Journal    *)
(* invariant is checked on the trace too.                                  *)
(*                                                                         *)
(* One write to the log is the spec's AppendRec once per record in it,    *)
(* taken one after another while l stays on the write (sub counts the     *)
(* records taken); the sizes are matched once the last is taken. So an    *)
(* acknowledgement after a write with no sync of the log has no Ack the   *)
(* spec can take (the walk's --fault no-sync: rejected, as a deadlock).   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, JournalTraceData

VARIABLES data, dur, dnow, ddur, dpend, pc, seq, dseq, hist, whist, acked, writes, crashes, compacts, torn, wrong,
          broken, found, lost, rots, aside, destroyed, l, sub

Unbounded == 1000000

\* SnapCap: the code's is 2^32 - 1, past what TLC's integers hold; the walk's snapshots are at most 8 bytes, so every one
\* fits under either, and Unbounded stands for it.
J == INSTANCE Journal WITH Hdr <- 16, SnapHdr <- 24, RecLens <- TraceRecLens, SnapLens <- TraceSnapLens,
                           SnapCap <- Unbounded,
                           MaxRots <- Unbounded, CutFails <- TRUE, MaxSeq <- TraceMaxSeq,
                           MaxWrites <- Unbounded, MaxCrashes <- Unbounded, MaxCompacts <- Unbounded, Bug <- "none"

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Sizes == [n \in {x \in J!Names : dnow[x] # 0} |-> Len(data[dnow[n]])]

Matches(k) ==
    LET r == Trace[k] IN
    /\ Sizes = r.sizes
    /\ acked = r.acked
    /\ r.op = "recover" => found = [k |-> r.k, s |-> r.s, cut |-> r.cut]

\* Between the records of one write the files are mid-step: nothing to match.
TraceMatches == sub = 0 => Matches(l)

FateOf(fs) == [n \in J!Names |-> IF n \in DOMAIN fs THEN fs[n] ELSE J!NoFate]

Step(r) ==
    IF r.op = "append" THEN r.name = "snapshot.tmp" /\ J!AppendSnap(r.n)
    ELSE IF r.op = "sync" THEN J!SyncFile(r.name)
    ELSE IF r.op = "syncdir" THEN J!SyncDir
    ELSE IF r.op = "create" THEN
        IF r.name = "snapshot.tmp" THEN J!CreateSnapTmp
        ELSE r.name = "log.new" /\ J!CreateLogNew
    ELSE IF r.op = "rename" THEN
        IF r.name = "snapshot.tmp" THEN J!RenameSnap
        ELSE r.name = "log.new" /\ J!RenameLog
    ELSE IF r.op = "remove" THEN J!RemoveTmp(r.name)
    \* A truncate in open is the cut; after a failed sync, the cut back to the log's durable length.
    ELSE IF r.op = "truncate" THEN
        IF pc = "failcut" THEN r.n = Len(dur[dnow["log"]]) /\ J!TruncAfterFail
        ELSE r.n = found.cut /\ J!Truncate
    ELSE IF r.op = "syncfail" THEN r.name = "log" /\ J!SyncFail
    ELSE IF r.op = "cutfail" THEN r.name = "log" /\ J!TruncFail
    ELSE IF r.op = "exit" THEN J!Exit
    ELSE IF r.op = "aside" THEN J!KeepAside
    ELSE IF r.op = "rot" THEN J!Rot(r.n)
    ELSE IF r.op = "recover" THEN J!Recover
    ELSE IF r.op = "crash" THEN J!CrashWith(r.keep, FateOf(r.fates))
    ELSE IF r.op = "ack" THEN J!Ack(r.n)
    \* append or compact refused at the highest record number (journal_walk --max-seq), the code's last number r.n:
    \* nothing changes
    ELSE IF r.op = "refuse" THEN r.n = seq /\ J!RefuseAtMax
    ELSE FALSE

traceVars == <<data, dur, dnow, ddur, dpend, pc, seq, dseq, hist, whist, acked, writes, crashes, compacts, torn, wrong,
               broken, found, lost, rots, aside, destroyed, l, sub>>

TraceInit == l = 1 /\ sub = 0 /\ J!Init

\* A write to the log: its records' AppendRec steps, one per TLC step.
IsWrite(r) == r.op = "append" /\ r.name = "log"

TraceNext ==
    /\ l < Len(Trace)
    /\ LET r == Trace[l + 1] IN
       IF IsWrite(r) THEN
           /\ sub < Len(r.lens)
           /\ J!AppendRec(r.lens[sub + 1])
           /\ IF sub + 1 = Len(r.lens) THEN l' = l + 1 /\ sub' = 0 ELSE l' = l /\ sub' = sub + 1
       ELSE
           /\ l' = l + 1
           /\ sub' = 0
           /\ Step(r)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == J!TypeOK
NotBroken == J!NotBroken
NoTornAccepted == J!NoTornAccepted
RecoveredWritten == J!RecoveredWritten
NoAckedLost == J!NoAckedLost
CutExact == J!CutExact
NoWholeRecordDestroyed == J!NoWholeRecordDestroyed
RefusesOnlyWithCause == J!RefusesOnlyWithCause
NoWrap == J!NoWrap

=============================================================================
