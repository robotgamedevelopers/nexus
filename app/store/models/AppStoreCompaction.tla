------------------------------ MODULE AppStoreCompaction ------------------------------
(* Store compaction off the owner's thread (app/store/compaction.cpp, journal.cpp publish_compaction; roadmap row
   3.6, t-sp-loop, part "compaction").

   begin (owner, O(1)) marks the log's durable end: the job's seq and the log's length then (`mark`). A worker then,
   with the owner committing all the while: reads the snapshot and the log's first `mark` records and writes
   snapshot.tmp (BuildStart); renames it to snapshot (BuildRename) and syncs the directory (BuildSync); copies the
   log's records after `mark`, as far as they are durable, into log.new (BuildCopy). finish (owner) appends the
   records committed since the copy (PubAppend); removes the floor and syncs (PubDropFloor); renames log.new to log and
   syncs (PubSwap); publishes a floor for the new log (PubFloor).

   Files: each of snapshot, log and log.floor has a live state (what the process sees) and a durable one (what a crash
   leaves). A directory operation is live at once and durable at the next successful directory sync. A sync that fails
   leaves the operation in limbo: it may or may not survive a crash, and later syncs do not settle it, until that name
   is changed and synced again (an fsync error is reported once). A crash keeps or drops each operation not yet
   durable. Records are their seqs; a log is the sequence of its batches' seqs; a floor is the seq and the length of
   the log it vouches for.

   A failed directory sync is sticky, as in v1.0.80 (src/store/store.cpp:876-878): the store refuses everything, and
   the engine fail-stops (Crash, then Open from what is durable).

   Bug "none" is the code. Reversed witnesses, each refused by TLC:
     "droptail"     the new log is written empty, as the in-line compaction's swap does (NoAckedLost).
     "keepfloor"    the old floor stays across the log swap: open refuses the store (NoAckedLost).
     "earlyreclaim" an abandoned job's slot is reused while its build still runs: two builds write snapshot.tmp at once
                    (OneWriter).
     "nosticky"     a failed directory sync in the publish is not sticky: the publish and the store go on (NoAckedLost). *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS MaxTx, MaxJobs, MaxCrash, Bug

Jobs == 1..MaxJobs
Phases == {"idle", "queued", "building", "built", "failed", "stopped", "dead"}
NoFloor == [seq |-> 0, len |-> 0]
NoTmp == [present |-> FALSE, seq |-> 0, whole |-> TRUE]
NoLogNew == [present |-> FALSE, recs |-> <<>>]
IdleJob == [phase |-> "idle", seq |-> 0, mark |-> 0, copied |-> 0, abandoned |-> FALSE, sticky |-> FALSE, step |-> 0]
Snap0 == [seq |-> 0, whole |-> TRUE]

VARIABLES
    up,          \* the process has the store open
    failed,      \* the store's sticky failure: it refuses everything; the engine fail-stops
    mem,         \* the store's committed seq in memory
    acked,       \* the highest seq whose commit returned ok (commits are acknowledged in order)
    snap, snapD, snapLimbo,     \* snapshot: [seq, whole], live and durable; seq 0 is none
    log, logD, logLimbo,        \* log: the seqs of its batches, live and durable
    floor, floorD, floorLimbo,  \* log.floor: [seq, len], live and durable; seq 0 is none
    tmp,         \* snapshot.tmp: [present, seq, whole]
    logNew,      \* log.new: [present, recs]
    jobs,        \* [Jobs -> [phase, seq, mark, copied, abandoned, sticky, step]]; step 0..3 of a building job
    nextJob,
    cur,         \* the store's compaction slot: a job, or 0
    writers,     \* the builds writing snapshot.tmp now
    pub,         \* the owner's publish step for cur: 0 none, 1..3 the steps done
    crashes

vars == <<up, failed, mem, acked, snap, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
          tmp, logNew, jobs, nextJob, cur, writers, pub, crashes>>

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

\* What a crash may leave of a name: its live state, or its durable one where they differ.
Poss(live, dur) == {live, dur}

CurPhase == IF cur = 0 THEN "none" ELSE jobs[cur].phase

\* A successful directory sync: every operation not in limbo becomes durable. `touched` names changed in this step;
\* their limbo, if any, ends: the new entry is the one synced.
SyncDir(snapT, logT, floorT, snapL, logL, floorL) ==
    /\ snapD' = IF snapT \/ ~snapLimbo THEN snapL ELSE snapD
    /\ snapLimbo' = (snapLimbo /\ ~snapT)
    /\ logD' = IF logT \/ ~logLimbo THEN logL ELSE logD
    /\ logLimbo' = (logLimbo /\ ~logT)
    /\ floorD' = IF floorT \/ ~floorLimbo THEN floorL ELSE floorD
    /\ floorLimbo' = (floorLimbo /\ ~floorT)

NoSync == UNCHANGED <<snapD, snapLimbo, logD, logLimbo, floorD, floorLimbo>>

Init ==
    /\ up = FALSE
    /\ failed = FALSE
    /\ mem = 0
    /\ acked = 0
    /\ snap = Snap0 /\ snapD = Snap0 /\ snapLimbo = FALSE
    /\ log = <<>> /\ logD = <<>> /\ logLimbo = FALSE
    /\ floor = NoFloor /\ floorD = NoFloor /\ floorLimbo = FALSE
    /\ tmp = NoTmp
    /\ logNew = NoLogNew
    /\ jobs = [j \in Jobs |-> IdleJob]
    /\ nextJob = 1
    /\ cur = 0
    /\ writers = {}
    /\ pub = 0
    /\ crashes = 0

Live == up /\ ~failed

\* Open: the journal's recovery, on what the crash left. Temporaries go; a floor is published (and synced) when batches
\* past it were replayed.
Open ==
    /\ ~up
    /\ RecOK(snap, log, floor)
    /\ LET after == SelectSeq(log, LAMBDA s : s > snap.seq)
           floorSeen == IF floor.seq > snap.seq THEN floor.seq ELSE 0
           fl == IF Len(after) > 0 /\ Last(log) > floorSeen THEN [seq |-> Last(log), len |-> Len(log)] ELSE floor
       IN /\ floor' = fl
          /\ floorD' = fl
    /\ up' = TRUE
    /\ failed' = FALSE
    /\ mem' = RecSeq(snap, log)
    /\ tmp' = NoTmp
    /\ logNew' = NoLogNew
    /\ UNCHANGED <<acked, snap, snapD, snapLimbo, log, logD, logLimbo, floorLimbo, jobs, nextJob, cur, writers, pub,
                   crashes>>

\* A commit: appended and synced, then its floor renamed in and the directory synced. Never held up by a compaction
\* that is out, only by the owner's own publish.
Commit ==
    /\ Live /\ pub = 0 /\ mem < MaxTx
    /\ log' = Append(log, mem + 1)
    /\ floor' = [seq |-> mem + 1, len |-> Len(log) + 1]
    /\ SyncDir(FALSE, FALSE, TRUE, snap, log', floor')
    /\ mem' = mem + 1
    /\ acked' = mem + 1
    /\ UNCHANGED <<up, failed, snap, tmp, logNew, jobs, nextJob, cur, writers, pub, crashes>>

\* An abandoned job keeps the slot until its build has ended.
Reclaimable(j) == jobs[j].abandoned /\ (jobs[j].phase # "building" \/ Bug = "earlyreclaim")

Begin ==
    /\ Live /\ pub = 0 /\ nextJob <= MaxJobs
    /\ IF cur = 0 THEN TRUE ELSE Reclaimable(cur)  \* an IF: TLC splits an action's \/ and would read jobs[0]
    /\ jobs' = [jobs EXCEPT ![nextJob] = [IdleJob EXCEPT !.phase = "queued", !.seq = mem, !.mark = Len(log)]]
    /\ cur' = nextJob
    /\ nextJob' = nextJob + 1
    /\ UNCHANGED <<up, failed, mem, acked, snap, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
                   tmp, logNew, writers, pub, crashes>>

\* Worker step 1: reads the snapshot and the log's first `mark` records, writes snapshot.tmp (synced data).
BuildStart(j) ==
    /\ up
    /\ jobs[j].phase = "queued" /\ ~jobs[j].abandoned
    /\ jobs' = [jobs EXCEPT ![j].phase = "building", ![j].step = 1]
    /\ writers' = writers \cup {j}
    /\ tmp' = [present |-> TRUE, seq |-> jobs[j].seq, whole |-> writers = {}]
    /\ UNCHANGED <<up, failed, mem, acked, snap, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
                   logNew, nextJob, cur, pub, crashes>>

\* A build that ends before its snapshot's rename: an I/O failure, or a stop (abandon). Nothing durable changed.
BuildFail(j) ==
    /\ jobs[j].phase = "building" /\ jobs[j].step = 1
    /\ jobs' = [jobs EXCEPT ![j].phase = "failed"]
    /\ writers' = writers \ {j}
    /\ tmp' = IF writers = {j} THEN NoTmp ELSE tmp
    /\ UNCHANGED <<up, failed, mem, acked, snap, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
                   logNew, nextJob, cur, pub, crashes>>

\* Worker step 2: snapshot.tmp becomes the snapshot (live). The old log still holds every record.
BuildRename(j) ==
    /\ jobs[j].phase = "building" /\ jobs[j].step = 1 /\ ~jobs[j].abandoned
    /\ tmp.present
    /\ LET base == SubSeq(log, 1, jobs[j].mark) IN
           /\ jobs[j].mark <= Len(log)
           /\ RecOK(snap, base, NoFloor)
           /\ RecSeq(snap, base) = jobs[j].seq
    /\ snap' = [seq |-> tmp.seq, whole |-> tmp.whole]
    /\ tmp' = NoTmp
    /\ writers' = writers \ {j}
    /\ jobs' = [jobs EXCEPT ![j].step = 2]
    /\ UNCHANGED <<up, failed, mem, acked, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
                   logNew, nextJob, cur, pub, crashes>>

\* Worker step 3: the directory sync. A failure leaves the rename in limbo and the job sticky: its release fails the
\* store.
BuildSync(j, ok) ==
    /\ jobs[j].phase = "building" /\ jobs[j].step = 2
    /\ IF ok
       THEN /\ SyncDir(TRUE, FALSE, FALSE, snap, log, floor)
            /\ jobs' = [jobs EXCEPT ![j].step = 3]
       ELSE /\ snapLimbo' = TRUE
            /\ UNCHANGED <<snapD, logD, logLimbo, floorD, floorLimbo>>
            /\ jobs' = [jobs EXCEPT ![j].phase = "failed", ![j].sticky = TRUE]
    /\ UNCHANGED <<up, failed, mem, acked, snap, log, floor, tmp, logNew, nextJob, cur, writers, pub, crashes>>

\* Worker step 4: log.new holds the log's records after `mark`, as far as they are durable now (synced data).
BuildCopy(j) ==
    /\ jobs[j].phase = "building" /\ jobs[j].step = 3
    /\ logNew' = [present |-> TRUE, recs |-> SubSeq(log, jobs[j].mark + 1, Len(log))]
    /\ jobs' = [jobs EXCEPT ![j].phase = "built", ![j].copied = Len(log)]
    /\ UNCHANGED <<up, failed, mem, acked, snap, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
                   tmp, nextJob, cur, writers, pub, crashes>>

\* The coordinator cancels, the engine closes, or the reply is never delivered. The slot comes free unless a build runs.
Abandon(j) ==
    /\ Live /\ pub = 0
    /\ jobs[j].phase \in {"queued", "building", "built", "failed"}
    /\ ~jobs[j].abandoned
    /\ jobs' = [jobs EXCEPT ![j].abandoned = TRUE,
                            ![j].phase = IF @ = "queued" THEN "stopped" ELSE @]
    /\ IF cur = j /\ jobs[j].phase # "building"
       THEN /\ cur' = 0
            /\ failed' = jobs[j].sticky
       ELSE UNCHANGED <<cur, failed>>
    /\ UNCHANGED <<up, mem, acked, snap, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
                   tmp, logNew, nextJob, writers, pub, crashes>>

\* finish on a job that did not build, or was abandoned: the slot comes free; a sticky job fails the store.
FinishUnbuilt ==
    /\ Live /\ pub = 0 /\ cur # 0
    /\ \/ jobs[cur].phase \in {"failed", "stopped"}
       \/ jobs[cur].phase = "built" /\ jobs[cur].abandoned
    /\ cur' = 0
    /\ failed' = jobs[cur].sticky
    /\ UNCHANGED <<up, mem, acked, snap, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
                   tmp, logNew, jobs, nextJob, writers, pub, crashes>>

\* A publish step failed: sticky, the publish stops; under "nosticky" it goes on (to step `next`).
Fails(next) ==
    IF Bug = "nosticky"
    THEN /\ pub' = next /\ UNCHANGED failed /\ cur' = IF next = 0 THEN 0 ELSE cur
    ELSE /\ failed' = TRUE /\ pub' = 0 /\ cur' = 0

\* Publish step 1: the records committed since the copy follow it in log.new (synced data). A failure here changed
\* nothing durable: the slot comes free and the store goes on.
PubAppend(ok) ==
    /\ Live /\ pub = 0 /\ cur # 0
    /\ jobs[cur].phase = "built" /\ ~jobs[cur].abandoned
    /\ IF ok
       THEN /\ logNew' = [present |-> TRUE,
                          recs |-> IF Bug = "droptail" THEN <<>>
                                   ELSE logNew.recs \o SubSeq(log, jobs[cur].copied + 1, Len(log))]
            /\ pub' = 1
            /\ UNCHANGED cur
       ELSE /\ UNCHANGED <<logNew, pub>>
            /\ cur' = 0
    /\ UNCHANGED <<up, failed, mem, acked, snap, snapD, snapLimbo, log, logD, logLimbo, floor, floorD, floorLimbo,
                   tmp, jobs, nextJob, writers, crashes>>

\* Step 2: the old floor goes (it names the old log's length), and the directory is synced.
PubDropFloor(ok) ==
    /\ up /\ ~failed /\ pub = 1
    /\ LET fl == IF Bug = "keepfloor" THEN floor ELSE NoFloor IN
       /\ floor' = fl
       /\ IF ok
          THEN /\ SyncDir(FALSE, FALSE, TRUE, snap, log, fl)
               /\ pub' = 2
               /\ UNCHANGED <<failed, cur>>
          ELSE /\ floorLimbo' = TRUE
               /\ UNCHANGED <<snapD, snapLimbo, logD, logLimbo, floorD>>
               /\ Fails(2)
    /\ UNCHANGED <<up, mem, acked, snap, log, tmp, logNew, jobs, nextJob, writers, crashes>>

\* Step 3: log.new becomes the log, and the directory is synced.
PubSwap(ok) ==
    /\ up /\ ~failed /\ pub = 2
    /\ log' = logNew.recs
    /\ logNew' = NoLogNew
    /\ IF ok
       THEN /\ SyncDir(FALSE, TRUE, FALSE, snap, logNew.recs, floor)
            /\ pub' = 3
            /\ UNCHANGED <<failed, cur>>
       ELSE /\ logLimbo' = TRUE
            /\ UNCHANGED <<snapD, snapLimbo, logD, floorD, floorLimbo>>
            /\ Fails(3)
    /\ UNCHANGED <<up, mem, acked, snap, floor, tmp, jobs, nextJob, writers, crashes>>

\* Step 4: a floor protects the new log when it holds any record; the slot comes free.
PubFloor(ok) ==
    /\ up /\ ~failed /\ pub = 3
    /\ IF Len(log) = 0
       THEN /\ UNCHANGED <<floor, snapD, snapLimbo, logD, logLimbo, floorD, floorLimbo, failed>>
            /\ pub' = 0 /\ cur' = 0
       ELSE LET fl == [seq |-> Last(log), len |-> Len(log)] IN
            /\ floor' = fl
            /\ IF ok
               THEN /\ SyncDir(FALSE, FALSE, TRUE, snap, log, fl)
                    /\ pub' = 0 /\ cur' = 0
                    /\ UNCHANGED failed
               ELSE /\ floorLimbo' = TRUE
                    /\ UNCHANGED <<snapD, snapLimbo, logD, logLimbo, floorD>>
                    /\ Fails(0)
    /\ UNCHANGED <<up, mem, acked, snap, log, tmp, logNew, jobs, nextJob, writers, crashes>>

\* The process dies, closes, or fail-stops: memory and every job go; each name keeps its live or its durable state.
Crash ==
    /\ up /\ (crashes < MaxCrash \/ failed)
    /\ \E s \in Poss(snap, snapD), l \in Poss(log, logD), f \in Poss(floor, floorD) :
          /\ snap' = s /\ snapD' = s
          /\ log' = l /\ logD' = l
          /\ floor' = f /\ floorD' = f
    /\ snapLimbo' = FALSE /\ logLimbo' = FALSE /\ floorLimbo' = FALSE
    /\ up' = FALSE
    /\ failed' = FALSE
    /\ mem' = 0
    /\ jobs' = [j \in Jobs |-> IF jobs[j].phase = "idle" THEN jobs[j] ELSE [jobs[j] EXCEPT !.phase = "dead"]]
    /\ cur' = 0
    /\ writers' = {}
    /\ pub' = 0
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<acked, tmp, logNew, nextJob>>

Next ==
    \/ Open
    \/ Commit
    \/ Begin
    \/ \E j \in Jobs : \/ BuildStart(j)
                       \/ BuildFail(j)
                       \/ BuildRename(j)
                       \/ \E ok \in BOOLEAN : BuildSync(j, ok)
                       \/ BuildCopy(j)
                       \/ Abandon(j)
    \/ FinishUnbuilt
    \/ \E ok \in BOOLEAN : \/ PubAppend(ok)
                           \/ PubDropFloor(ok)
                           \/ PubSwap(ok)
                           \/ PubFloor(ok)
    \/ Crash

Spec == Init /\ [][Next]_vars

\* ---- Invariants ----

TypeOK ==
    /\ up \in BOOLEAN /\ failed \in BOOLEAN
    /\ mem \in 0..MaxTx /\ acked \in 0..MaxTx
    /\ \A j \in Jobs : jobs[j].phase \in Phases
    /\ cur \in 0..MaxJobs
    /\ pub \in 0..3
    /\ writers \subseteq Jobs

\* Were the process to die now, whatever each name kept, open accepts the files and recovers every acknowledged
\* commit.
NoAckedLost ==
    \A s \in Poss(snap, snapD), l \in Poss(log, logD), f \in Poss(floor, floorD) :
        RecOK(s, l, f) /\ RecSeq(s, l) >= acked

\* The open store holds every acknowledged commit.
MemHoldsAcked == up => mem = acked

\* At most one build writes snapshot.tmp, and the snapshot is never a mix of two.
OneWriter ==
    /\ Cardinality(writers) <= 1
    /\ snap.whole /\ snapD.whole

=============================================================================
