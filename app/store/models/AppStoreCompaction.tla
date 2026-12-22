------------------------------ MODULE AppStoreCompaction ------------------------------
(* Store compaction off the owner's thread (app/store/compaction.cpp, journal.cpp publish_compaction; roadmap row
   3.6, t-sp-loop, part "compaction").

   begin (owner, O(1)) marks the log's durable end: the job's seq and the log's length then (`mark`), and from then
   every commit is also kept as the journal's tail. A worker rebuilds the state at the job's seq from the snapshot and
   the log's first `mark` records alone, and writes snapshot.tmp. The owner goes on committing all the while. finish
   (owner) publishes, one durable step at a time: snapshot.tmp becomes the snapshot; the tail is written as log.new;
   the old floor goes; log.new becomes the log; a floor protects the new log. A crash may come between any two durable
   steps, and recovery is the journal's open. Abandoning a job (the coordinator cancelling it, the engine closing, a
   reply never delivered) frees the slot only once its build has ended.

   Records are their seqs; a log is the sequence of the seqs of its batches; a floor is the seq and the length of
   the log it vouches for; files are durable after each step (the code syncs the directory after each).

   Bug "none" is the code. Reversed witnesses, each refused by TLC:
     "droptail"     the new log is written empty, as the in-line compaction's swap does: commits made while the
                    snapshot was built are lost (NoAckedLost).
     "keepfloor"    the old floor stays across the log swap: it names a log longer than the new one, and open refuses
                    the store (NoAckedLost).
     "earlyreclaim" an abandoned job's slot is reused while its build still runs: two builds write snapshot.tmp at once
                    (OneWriter). *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS MaxTx, MaxJobs, MaxCrash, Bug

Jobs == 1..MaxJobs
Phases == {"idle", "queued", "building", "built", "failed", "stopped", "dead"}
NoFloor == [seq |-> 0, len |-> 0]
NoTmp == [present |-> FALSE, seq |-> 0, whole |-> TRUE]
NoLogNew == [present |-> FALSE, recs |-> <<>>]
IdleJob == [phase |-> "idle", seq |-> 0, mark |-> 0, abandoned |-> FALSE]

VARIABLES
    up,        \* the store is open
    mem,       \* the store's committed seq in memory
    acked,     \* the highest seq whose commit returned ok (commits are acknowledged in order)
    snap,      \* [seq, whole]: the durable snapshot; seq 0 is no snapshot (an empty store)
    log,       \* the log: the seqs of its batches
    floor,     \* log.floor: [seq, len]; seq 0 is none
    tmp,       \* snapshot.tmp: [present, seq, whole]
    logNew,    \* log.new: [present, recs]
    jobs,      \* [Jobs -> [phase, seq, mark, abandoned]]
    nextJob,
    cur,       \* the store's compaction slot: a job, or 0
    tail,      \* the journal's tail: the commits since the mark
    marked,    \* the journal keeps a tail
    writers,   \* the builds writing snapshot.tmp now
    pub,       \* the owner's publish step for cur: 0 none, 1..4 the steps done
    crashes

vars == <<up, mem, acked, snap, log, floor, tmp, logNew, jobs, nextJob, cur, tail, marked, writers, pub, crashes>>

Last(s) == s[Len(s)]

\* What the journal's open accepts.
RecOK(sn, lg, fl) ==
    /\ sn.whole
    /\ \/ fl.seq = 0
       \/ fl.seq <= sn.seq
       \/ fl.len >= 1 /\ fl.len <= Len(lg) /\ lg[fl.len] = fl.seq
    /\ (Len(lg) > 0 => Last(lg) >= sn.seq)
    /\ LET after == SelectSeq(lg, LAMBDA s : s > sn.seq) IN
           Len(after) > 0 => after[1] = sn.seq + 1

\* The seq open recovers to.
RecSeq(sn, lg) == IF Len(lg) > 0 /\ Last(lg) > sn.seq THEN Last(lg) ELSE sn.seq

CurPhase == IF cur = 0 THEN "none" ELSE jobs[cur].phase

Init ==
    /\ up = FALSE
    /\ mem = 0
    /\ acked = 0
    /\ snap = [seq |-> 0, whole |-> TRUE]
    /\ log = <<>>
    /\ floor = NoFloor
    /\ tmp = NoTmp
    /\ logNew = NoLogNew
    /\ jobs = [j \in Jobs |-> IdleJob]
    /\ nextJob = 1
    /\ cur = 0
    /\ tail = <<>>
    /\ marked = FALSE
    /\ writers = {}
    /\ pub = 0
    /\ crashes = 0

\* Open: the journal's recovery. Temporaries are removed; a floor is published when batches past it were replayed.
Open ==
    /\ ~up
    /\ RecOK(snap, log, floor)
    /\ LET after == SelectSeq(log, LAMBDA s : s > snap.seq)
           floorSeen == IF floor.seq > snap.seq THEN floor.seq ELSE 0
       IN floor' = IF Len(after) > 0 /\ Last(log) > floorSeen
                   THEN [seq |-> Last(log), len |-> Len(log)] ELSE floor
    /\ up' = TRUE
    /\ mem' = RecSeq(snap, log)
    /\ tmp' = NoTmp
    /\ logNew' = NoLogNew
    /\ UNCHANGED <<acked, snap, log, jobs, nextJob, cur, tail, marked, writers, pub, crashes>>

\* A commit: never held up by a compaction that is out, only by the owner's own publish.
Commit ==
    /\ up /\ pub = 0 /\ mem < MaxTx
    /\ log' = Append(log, mem + 1)
    /\ floor' = [seq |-> mem + 1, len |-> Len(log) + 1]
    /\ mem' = mem + 1
    /\ acked' = mem + 1
    /\ tail' = IF marked THEN Append(tail, mem + 1) ELSE tail
    /\ UNCHANGED <<up, snap, tmp, logNew, jobs, nextJob, cur, marked, writers, pub, crashes>>

\* An abandoned job keeps the slot until its build has ended.
Reclaimable(j) == jobs[j].abandoned /\ (jobs[j].phase # "building" \/ Bug = "earlyreclaim")

Begin ==
    /\ up /\ pub = 0 /\ nextJob <= MaxJobs
    /\ IF cur = 0 THEN TRUE ELSE Reclaimable(cur)  \* an IF: TLC splits an action's \/ and would read jobs[0]
    /\ jobs' = [jobs EXCEPT ![nextJob] = [phase |-> "queued", seq |-> mem, mark |-> Len(log), abandoned |-> FALSE]]
    /\ cur' = nextJob
    /\ nextJob' = nextJob + 1
    /\ marked' = TRUE
    /\ tail' = <<>>
    /\ UNCHANGED <<up, mem, acked, snap, log, floor, tmp, logNew, writers, pub, crashes>>

\* The worker starts: it reads the snapshot and the log's first `mark` records, and starts writing snapshot.tmp.
BuildStart(j) ==
    /\ up
    /\ jobs[j].phase = "queued" /\ ~jobs[j].abandoned
    /\ jobs' = [jobs EXCEPT ![j].phase = "building"]
    /\ writers' = writers \cup {j}
    /\ tmp' = [present |-> TRUE, seq |-> jobs[j].seq, whole |-> writers = {}]
    /\ UNCHANGED <<up, mem, acked, snap, log, floor, logNew, nextJob, cur, tail, marked, pub, crashes>>

\* The worker ends. `ok` FALSE is an I/O failure. A build stopped by abandon fails; a failed build removes its tmp.
BuildEnd(j, ok) ==
    /\ jobs[j].phase = "building"
    /\ LET prefixOK == jobs[j].mark <= Len(log)
           base == SubSeq(log, 1, jobs[j].mark)
           good == /\ ok
                   /\ ~jobs[j].abandoned
                   /\ prefixOK
                   /\ RecOK(snap, base, NoFloor)
                   /\ RecSeq(snap, base) = jobs[j].seq
       IN /\ jobs' = [jobs EXCEPT ![j].phase = IF good THEN "built" ELSE "failed"]
          /\ tmp' = IF good THEN tmp ELSE NoTmp
    /\ writers' = writers \ {j}
    /\ UNCHANGED <<up, mem, acked, snap, log, floor, logNew, nextJob, cur, tail, marked, pub, crashes>>

\* The coordinator cancels, the engine closes, or the reply is never delivered.
Abandon(j) ==
    /\ up /\ pub = 0
    /\ jobs[j].phase \in {"queued", "building", "built", "failed"}
    /\ ~jobs[j].abandoned
    /\ jobs' = [jobs EXCEPT ![j].abandoned = TRUE,
                            ![j].phase = IF @ = "queued" THEN "stopped" ELSE @]
    /\ IF cur = j /\ jobs[j].phase # "building"
       THEN /\ cur' = 0
            /\ marked' = FALSE
            /\ tail' = <<>>
       ELSE UNCHANGED <<cur, marked, tail>>
    /\ UNCHANGED <<up, mem, acked, snap, log, floor, tmp, logNew, nextJob, writers, pub, crashes>>

\* finish on a job that did not build, or was abandoned: the slot comes free, nothing on disk changes.
FinishUnbuilt ==
    /\ up /\ pub = 0 /\ cur # 0
    /\ \/ jobs[cur].phase \in {"failed", "stopped"}
       \/ jobs[cur].phase = "built" /\ jobs[cur].abandoned
    /\ cur' = 0
    /\ marked' = FALSE
    /\ tail' = <<>>
    /\ UNCHANGED <<up, mem, acked, snap, log, floor, tmp, logNew, jobs, nextJob, writers, pub, crashes>>

\* Publish step 1: snapshot.tmp becomes the snapshot. The old log still holds every batch.
PubSnapshot ==
    /\ up /\ pub = 0 /\ cur # 0
    /\ jobs[cur].phase = "built" /\ ~jobs[cur].abandoned
    /\ tmp.present
    /\ snap' = [seq |-> tmp.seq, whole |-> tmp.whole]
    /\ tmp' = NoTmp
    /\ marked' = FALSE
    /\ pub' = 1
    /\ UNCHANGED <<up, mem, acked, log, floor, logNew, jobs, nextJob, cur, tail, writers, crashes>>

\* Step 2: the tail is durable as log.new, and the old floor is gone.
PubLogNew ==
    /\ up /\ pub = 1
    /\ logNew' = [present |-> TRUE, recs |-> IF Bug = "droptail" THEN <<>> ELSE tail]
    /\ floor' = IF Bug = "keepfloor" THEN floor ELSE NoFloor
    /\ pub' = 2
    /\ UNCHANGED <<up, mem, acked, snap, log, tmp, jobs, nextJob, cur, tail, marked, writers, crashes>>

\* Step 3: log.new becomes the log.
PubSwap ==
    /\ up /\ pub = 2
    /\ log' = logNew.recs
    /\ logNew' = NoLogNew
    /\ pub' = 3
    /\ UNCHANGED <<up, mem, acked, snap, floor, tmp, jobs, nextJob, cur, tail, marked, writers, crashes>>

\* Step 4: a floor protects the new log when it holds any batch; the slot comes free.
PubFloor ==
    /\ up /\ pub = 3
    /\ floor' = IF Len(log) > 0 THEN [seq |-> Last(log), len |-> Len(log)] ELSE floor
    /\ pub' = 0
    /\ cur' = 0
    /\ tail' = <<>>
    /\ UNCHANGED <<up, mem, acked, snap, log, tmp, logNew, jobs, nextJob, marked, writers, crashes>>

\* The process dies, or closes: memory and every job go; the files stay as they are.
Crash ==
    /\ up /\ crashes < MaxCrash
    /\ up' = FALSE
    /\ mem' = 0
    /\ jobs' = [j \in Jobs |-> IF jobs[j].phase = "idle" THEN jobs[j] ELSE [jobs[j] EXCEPT !.phase = "dead"]]
    /\ cur' = 0
    /\ tail' = <<>>
    /\ marked' = FALSE
    /\ writers' = {}
    /\ pub' = 0
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<acked, snap, log, floor, tmp, logNew, nextJob>>

Next ==
    \/ Open
    \/ Commit
    \/ Begin
    \/ \E j \in Jobs : \/ BuildStart(j)
                       \/ \E ok \in BOOLEAN : BuildEnd(j, ok)
                       \/ Abandon(j)
    \/ FinishUnbuilt
    \/ PubSnapshot
    \/ PubLogNew
    \/ PubSwap
    \/ PubFloor
    \/ Crash

Spec == Init /\ [][Next]_vars

\* ---- Invariants ----

TypeOK ==
    /\ up \in BOOLEAN
    /\ mem \in 0..MaxTx /\ acked \in 0..MaxTx
    /\ \A j \in Jobs : jobs[j].phase \in Phases
    /\ cur \in 0..MaxJobs
    /\ pub \in 0..3
    /\ writers \subseteq Jobs

\* Were the process to die now, open would accept the files and recover every acknowledged commit.
NoAckedLost ==
    /\ RecOK(snap, log, floor)
    /\ RecSeq(snap, log) >= acked

\* The open store holds every acknowledged commit.
MemHoldsAcked == up => mem = acked

\* At most one build writes snapshot.tmp, and the snapshot is never a mix of two.
OneWriter ==
    /\ Cardinality(writers) <= 1
    /\ snap.whole

\* The tail is exactly the commits since the mark of the job in the slot.
TailIsSinceMark ==
    (marked /\ cur # 0) => tail = [i \in 1..(mem - jobs[cur].seq) |-> jobs[cur].seq + i]

=============================================================================
