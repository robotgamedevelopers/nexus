----------------------------- MODULE AppStore -----------------------------
(* Formal specification of Engine Layer A2: Transactional Store (app/store/).
   Models:
   - Single-writer OS lock exclusivity (AcquireLock / ReleaseLock / Crash)
   - Multi-record atomic transactions framed as single CRC-32C journal batches
   - Post-commit durable watch notifications (never fired before SyncLog)
   - Crash recovery: torn/partial tail batch truncation vs fail-loud mid-log corruption
   - Additive-only schema version checks across builds & rollbacks
   - Two-phase durable snapshot + log replacement compaction without losing committed state or history

   Bug # "none" activates reversed witnesses to confirm TLC catches every invariant breach. *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Procs,          \* e.g. {"p1", "p2"}
    Keys,           \* e.g. {"k1", "k2"}
    Vals,           \* e.g. {1, 2}
    MaxTx,          \* bound on committed tx sequence numbers
    MaxCrash,       \* bound on crashes / disk faults
    MaxCompact,     \* bound on compactions
    ReaderMajor,    \* max major version readable by this build
    RollbackMajor,  \* max major version readable by rollback target
    Bug             \* "none" | "splitwrite" | "watchbefore" | "losesnap" | "badmajor" | "nolock" | "ignoremid"

VARIABLES
    lockHolder,     \* "none" or p \in Procs
    openProc,       \* "none" or p \in Procs (which process has an open, ready Store)
    failed,         \* BOOLEAN: current open handle hit a write/sync I/O failure
    refused,        \* BOOLEAN: last Open refused due to mid-log corruption or incompatible schema
    diskCorrupted,  \* BOOLEAN: ghost bit set only by media fault InjectMidCorrupt
    openedWithMidCorrupt, \* BOOLEAN: ghost bit set if OpenStore opened a mid-corrupted log
    memState,       \* [Keys -> [val: {0} \cup Vals, ver: 0..MaxTx]]
    memSeq,         \* 0..MaxTx: highest committed seq in memory
    memHistory,     \* sequence of [seq: 1..MaxTx, ops: [Keys -> {-1, 0} \cup Vals]]
    pendingTx,      \* [present: BOOLEAN, seq: 0..MaxTx, ops: ..., minMaj: 1..2, minor: 0..1]
    logMem,         \* sequence of on-disk log slots (may hold un-synced tail)
    logDur,         \* sequence of durable log slots
    snapTmp,        \* temporary snapshot record written before rename
    snapDur,        \* durable renamed snapshot record
    acked,          \* SUBSET (1..MaxTx): transactions whose commit() returned Ok
    truthTx,        \* sequence of actually committed transactions (index = seq)
    watches,        \* sequence of [seq, ops, durableWhenFired] watch batches delivered
    crashes,        \* 0..MaxCrash
    compactions     \* 0..MaxCompact

vars == <<lockHolder, openProc, failed, refused, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory,
          pendingTx, logMem, logDur, snapTmp, snapDur, acked, truthTx,
          watches, crashes, compactions>>

EmptyState == [k \in Keys |-> [val |-> 0, ver |-> 0]]
NoOps == [k \in Keys |-> -1]

ApplyOps(st, s, ops) ==
    [k \in Keys |-> IF ops[k] = -1 THEN st[k] ELSE [val |-> ops[k], ver |-> s]]

RECURSIVE EvalUpTo(_, _, _)
EvalUpTo(hist, limit, st) ==
    IF hist = <<>> THEN st
    ELSE LET h == Head(hist) IN
         IF h.seq <= limit
         THEN EvalUpTo(Tail(hist), limit, ApplyOps(st, h.seq, h.ops))
         ELSE st

Slot(s, ops, minMaj, minor, intact) ==
    [seq |-> s, ops |-> ops, minMaj |-> minMaj, minor |-> minor, intact |-> intact]

NoSnap == [present |-> FALSE, seq |-> 0, state |-> EmptyState, history |-> <<>>, minMaj |-> 1]
MakeSnap(s, st, hist, mm) == [present |-> TRUE, seq |-> s, state |-> st, history |-> hist, minMaj |-> mm]
NoTx == [present |-> FALSE, seq |-> 0, ops |-> NoOps, minMaj |-> 1, minor |-> 0]
MakeTx(s, ops, mm, mn) == [present |-> TRUE, seq |-> s, ops |-> ops, minMaj |-> mm, minor |-> mn]

LogPrefixValidLen(lg) ==
    LET okPrefix(i) == \A j \in 1..i :
            /\ lg[j].intact
            /\ (j = 1 \/ lg[j].seq = lg[j-1].seq + 1 \/ lg[j].seq = lg[j-1].seq)
        validSet == {0} \cup {i \in 1..Len(lg) : okPrefix(i)}
    IN CHOOSE m \in validSet : \A k \in validSet : m >= k

HasMidCorrupt(lg) ==
    LET k == LogPrefixValidLen(lg)
    IN /\ k < Len(lg)
       /\ \E j \in (k+1)..Len(lg) : lg[j].intact

DurableSeqsWith(lg, sn) ==
    LET snapSeq == IF sn.present THEN sn.seq ELSE 0
        k == LogPrefixValidLen(lg)
        logSeqs == {lg[i].seq : i \in 1..k}
    IN (1..snapSeq) \cup logSeqs

DurableSeqs == DurableSeqsWith(logDur, snapDur)

\* Multi-record mutations over Keys: update multiple keys atomically in one batch.
OpCandidates ==
    { [k \in Keys |-> IF k = "k1" THEN v1 ELSE v2] : v1 \in ({0} \cup Vals), v2 \in ({0} \cup Vals) } \
    { [k \in Keys |-> 0] }

Init ==
    /\ lockHolder = "none"
    /\ openProc = "none"
    /\ failed = FALSE
    /\ refused = FALSE
    /\ diskCorrupted = FALSE
    /\ openedWithMidCorrupt = FALSE
    /\ memState = EmptyState
    /\ memSeq = 0
    /\ memHistory = <<>>
    /\ pendingTx = NoTx
    /\ logMem = <<>>
    /\ logDur = <<>>
    /\ snapTmp = NoSnap
    /\ snapDur = NoSnap
    /\ acked = {}
    /\ truthTx = <<>>
    /\ watches = <<>>
    /\ crashes = 0
    /\ compactions = 0

\* 1. Single-writer OS lock acquisition (must happen before reading/opening).
AcquireLock(p) ==
    /\ lockHolder = "none" \/ Bug = "nolock"
    /\ openProc # p
    /\ lockHolder' = p
    /\ refused' = FALSE
    /\ UNCHANGED <<openProc, failed, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory, pendingTx,
                 logMem, logDur, snapTmp, snapDur, acked, truthTx, watches, crashes, compactions>>

ReleaseLock(p) ==
    /\ lockHolder = p
    /\ ~pendingTx.present
    /\ lockHolder' = "none"
    /\ openProc' = IF openProc = p THEN "none" ELSE openProc
    /\ failed' = FALSE
    /\ memState' = EmptyState
    /\ memSeq' = 0
    /\ memHistory' = <<>>
    /\ UNCHANGED <<refused, diskCorrupted, openedWithMidCorrupt, pendingTx, logMem, logDur, snapTmp, snapDur, acked, truthTx, watches, crashes, compactions>>

\* 2. Open and recover store while holding lock.
OpenStore(p) ==
    /\ lockHolder = p
    /\ openProc = "none"
    /\ LET k == LogPrefixValidLen(logDur)
           mid == HasMidCorrupt(logDur)
           truncLog == IF mid /\ Bug # "ignoremid" THEN logDur
                       ELSE SubSeq(logDur, 1, k)
           snapS == IF snapDur.present THEN snapDur.seq ELSE 0
           snapBad == snapDur.present /\ snapDur.minMaj > ReaderMajor
           logBad == \E i \in 1..Len(truncLog) : truncLog[i].minMaj > ReaderMajor
           badSchema == (snapBad \/ logBad) /\ Bug # "badmajor"
           seqGap == /\ snapDur.present
                     /\ Len(truncLog) > 0
                     /\ truncLog[Len(truncLog)].seq < snapS
       IN
       IF (mid /\ Bug # "ignoremid") \/ badSchema \/ seqGap THEN
           /\ refused' = TRUE
           /\ openProc' = "none"
           /\ UNCHANGED <<lockHolder, failed, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory, pendingTx,
                        logMem, logDur, snapTmp, snapDur, acked, truthTx, watches, crashes, compactions>>
       ELSE
           LET baseSt == IF snapDur.present THEN snapDur.state ELSE EmptyState
               baseHist == IF snapDur.present THEN snapDur.history ELSE <<>>
               afterSnap == SelectSeq(truncLog, LAMBDA r : r.seq > snapS)
               recSt == EvalUpTo(afterSnap, MaxTx, baseSt)
               lastSeq == IF Len(afterSnap) > 0 THEN afterSnap[Len(afterSnap)].seq ELSE snapS
               newHist == baseHist \o [i \in 1..Len(afterSnap) |-> [seq |-> afterSnap[i].seq, ops |-> afterSnap[i].ops]]
           IN
           /\ snapTmp' = NoSnap
           /\ logDur' = truncLog
           /\ logMem' = truncLog
           /\ memState' = recSt
           /\ memSeq' = lastSeq
           /\ memHistory' = newHist
           /\ openProc' = p
           /\ failed' = FALSE
           /\ refused' = FALSE
           /\ openedWithMidCorrupt' = (openedWithMidCorrupt \/ mid)
           /\ UNCHANGED <<lockHolder, diskCorrupted, pendingTx, snapDur, acked, truthTx, watches, crashes, compactions>>

\* 3. Stage & write a multi-record transaction to logMem (not durable until SyncLog).
BeginTx(p) ==
    /\ openProc = p
    /\ ~failed
    /\ ~pendingTx.present
    /\ memSeq < MaxTx
    /\ LET s == memSeq + 1 IN
       \E ops \in OpCandidates, minMaj \in {1, 2}, minor \in {0, 1} :
           /\ (minMaj <= RollbackMajor \/ Bug = "badmajor")
           /\ LET tx == MakeTx(s, ops, minMaj, minor)
                  split1 == Slot(s, [k \in Keys |-> IF k = "k1" THEN ops["k1"] ELSE -1], minMaj, minor, TRUE)
                  split2 == Slot(s, [k \in Keys |-> IF k = "k2" THEN ops["k2"] ELSE -1], minMaj, minor, TRUE)
                  whole == Slot(s, ops, minMaj, minor, TRUE)
              IN
              /\ pendingTx' = tx
              /\ logMem' = IF Bug = "splitwrite"
                           THEN logMem \o <<split1, split2>>
                           ELSE Append(logMem, whole)
              /\ watches' = IF Bug = "watchbefore"
                            THEN Append(watches, [seq |-> s, ops |-> ops, durableWhenFired |-> (s \in DurableSeqs)])
                            ELSE watches
              /\ UNCHANGED <<lockHolder, openProc, failed, refused, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory,
                           logDur, snapTmp, snapDur, acked, truthTx, crashes, compactions>>

\* 4. Sync pending transaction batch to durable storage, then update memory, ack, and fire watch.
SyncLog(p) ==
    /\ openProc = p
    /\ ~failed
    /\ pendingTx.present
    /\ LET tx == pendingTx
           s == tx.seq
           newSt == ApplyOps(memState, s, tx.ops)
           durNow == DurableSeqsWith(logMem, snapDur)
       IN
       /\ logDur' = logMem
       /\ memState' = newSt
       /\ memSeq' = s
       /\ memHistory' = Append(memHistory, [seq |-> s, ops |-> tx.ops])
       /\ acked' = acked \cup {s}
       /\ truthTx' = Append(truthTx, [seq |-> s, ops |-> tx.ops])
       /\ watches' = IF Bug = "watchbefore" THEN watches
                     ELSE Append(watches, [seq |-> s, ops |-> tx.ops, durableWhenFired |-> (s \in durNow)])
       /\ pendingTx' = NoTx
       /\ UNCHANGED <<lockHolder, openProc, failed, refused, diskCorrupted, openedWithMidCorrupt, logMem, snapTmp, snapDur, crashes, compactions>>

\* 5. Sync fails with an I/O error: fail-unsynced cuts logMem back to durable prefix, no ack, no watch.
SyncFail(p) ==
    /\ openProc = p
    /\ ~failed
    /\ pendingTx.present
    /\ logMem' = logDur
    /\ pendingTx' = NoTx
    /\ failed' = TRUE
    /\ UNCHANGED <<lockHolder, openProc, refused, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory,
                 logDur, snapTmp, snapDur, acked, truthTx, watches, crashes, compactions>>

\* 6. Compaction: WriteSnap -> RenameSnap -> SwapLog.
CompactWriteSnap(p) ==
    /\ openProc = p
    /\ ~failed
    /\ ~pendingTx.present
    /\ logDur = logMem
    /\ memSeq > 0
    /\ (~snapDur.present \/ memSeq > snapDur.seq \/ Len(logDur) > 0)
    /\ ~snapTmp.present
    /\ compactions < MaxCompact
    /\ LET hist == IF Bug = "losesnap" THEN <<>> ELSE memHistory
           mm == 1
       IN
       /\ snapTmp' = MakeSnap(memSeq, memState, hist, mm)
       /\ UNCHANGED <<lockHolder, openProc, failed, refused, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory,
                    pendingTx, logMem, logDur, snapDur, acked, truthTx, watches, crashes, compactions>>

CompactRenameSnap(p) ==
    /\ openProc = p
    /\ ~failed
    /\ ~pendingTx.present
    /\ logDur = logMem
    /\ snapTmp.present
    /\ Bug # "losesnap"
    /\ snapDur' = snapTmp
    /\ snapTmp' = NoSnap
    /\ UNCHANGED <<lockHolder, openProc, failed, refused, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory,
                 pendingTx, logMem, logDur, acked, truthTx, watches, crashes, compactions>>

CompactSwapLog(p) ==
    /\ openProc = p
    /\ ~failed
    /\ ~pendingTx.present
    /\ logDur = logMem
    /\ compactions < MaxCompact
    /\ Len(logDur) > 0
    /\ (snapDur.present /\ snapDur.seq = memSeq) \/ (Bug = "losesnap" /\ snapTmp.present)
    /\ logDur' = <<>>
    /\ logMem' = <<>>
    /\ compactions' = compactions + 1
    /\ UNCHANGED <<lockHolder, openProc, failed, refused, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory,
                 pendingTx, snapTmp, snapDur, acked, truthTx, watches, crashes>>

\* 7. Crash at any moment (optionally leaving a torn tail on logDur when logMem > logDur).
CrashClean ==
    /\ lockHolder # "none"
    /\ crashes < MaxCrash
    /\ crashes' = crashes + 1
    /\ lockHolder' = "none"
    /\ openProc' = "none"
    /\ failed' = FALSE
    /\ refused' = FALSE
    /\ memState' = EmptyState
    /\ memSeq' = 0
    /\ memHistory' = <<>>
    /\ pendingTx' = NoTx
    /\ logMem' = logDur
    /\ UNCHANGED <<diskCorrupted, openedWithMidCorrupt, logDur, snapTmp, snapDur, acked, truthTx, watches, compactions>>

CrashTornTail ==
    /\ lockHolder # "none"
    /\ pendingTx.present
    /\ Len(logMem) > Len(logDur)
    /\ crashes < MaxCrash
    /\ crashes' = crashes + 1
    /\ lockHolder' = "none"
    /\ openProc' = "none"
    /\ failed' = FALSE
    /\ refused' = FALSE
    /\ memState' = EmptyState
    /\ memSeq' = 0
    /\ memHistory' = <<>>
    /\ pendingTx' = NoTx
    /\ LET torn == IF Bug = "splitwrite" /\ Len(logMem) >= Len(logDur) + 2
                   THEN Append(logDur, logMem[Len(logDur) + 1])  \* keeps first half of split multi-record tx!
                   ELSE Append(logDur, Slot(0, NoOps, 1, 0, FALSE))
       IN
       /\ logDur' = torn
       /\ logMem' = torn
       /\ UNCHANGED <<diskCorrupted, openedWithMidCorrupt, snapTmp, snapDur, acked, truthTx, watches, compactions>>

\* 8. Inject mid-log disk corruption (first slot damaged while a later intact slot remains).
InjectMidCorrupt ==
    /\ openProc = "none"
    /\ lockHolder = "none"
    /\ Len(logDur) >= 2
    /\ logDur[1].intact
    /\ logDur[2].intact
    /\ crashes < MaxCrash
    /\ crashes' = crashes + 1
    /\ diskCorrupted' = TRUE
    /\ logDur' = [logDur EXCEPT ![1].intact = FALSE]
    /\ logMem' = logDur'
    /\ UNCHANGED <<lockHolder, openProc, failed, refused, openedWithMidCorrupt, memState, memSeq, memHistory,
                 pendingTx, snapTmp, snapDur, acked, truthTx, watches, compactions>>

Next ==
    \/ \E p \in Procs :
        \/ AcquireLock(p)
        \/ ReleaseLock(p)
        \/ OpenStore(p)
        \/ BeginTx(p)
        \/ SyncLog(p)
        \/ SyncFail(p)
        \/ CompactWriteSnap(p)
        \/ CompactRenameSnap(p)
        \/ CompactSwapLog(p)
    \/ CrashClean
    \/ CrashTornTail
    \/ InjectMidCorrupt

Spec == Init /\ [][Next]_vars

\* ---- Invariants ----

TypeOK ==
    /\ lockHolder \in {"none"} \cup Procs
    /\ openProc \in {"none"} \cup Procs
    /\ failed \in BOOLEAN
    /\ refused \in BOOLEAN
    /\ diskCorrupted \in BOOLEAN
    /\ openedWithMidCorrupt \in BOOLEAN
    /\ crashes \in 0..MaxCrash
    /\ compactions \in 0..MaxCompact

LockMutex ==
    ~(openProc # "none" /\ lockHolder # openProc)

TxAtomic ==
    openProc # "none" =>
        /\ memSeq <= Len(truthTx)
        /\ memState = EvalUpTo(truthTx, memSeq, EmptyState)

WatchDurable ==
    \A i \in 1..Len(watches) : watches[i].durableWhenFired

NoAckedLost ==
    ~diskCorrupted =>
        /\ \A s \in acked : s \in DurableSeqs
        /\ (openProc # "none" => \A s \in acked : s <= memSeq)
        /\ (openProc # "none" /\ memSeq > 0 =>
             \A s \in 1..memSeq : \E i \in 1..Len(memHistory) : memHistory[i].seq = s)

SchemaSafe ==
    openProc # "none" =>
        /\ (~snapDur.present \/ snapDur.minMaj <= ReaderMajor)
        /\ \A i \in 1..Len(logDur) : logDur[i].minMaj <= ReaderMajor

MidCorruptRefused ==
    ~openedWithMidCorrupt

HistoryFloor ==
    IF Len(memHistory) = 0 THEN memSeq ELSE memHistory[1].seq

EvalHistoryAt(s) ==
    LET base == IF HistoryFloor > 1 THEN EvalUpTo(truthTx, HistoryFloor - 1, EmptyState) ELSE EmptyState
        kept == SelectSeq(memHistory, LAMBDA h : h.seq <= s)
    IN EvalUpTo(kept, Len(kept), base)

HistoryFloorSafe ==
    openProc # "none" =>
        /\ HistoryFloor <= memSeq
        /\ \A s \in HistoryFloor..memSeq :
             (s = 0 \/ EvalHistoryAt(s) = EvalUpTo(truthTx, s, EmptyState))

=============================================================================
