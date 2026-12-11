--------------------------- MODULE AppStoreTrace ---------------------------
(* Trace validation: binds AppStore.tla to a seeded run of the real C++
   nexus::app::store::Store in app/store/tests/store_walk.cpp. *)
EXTENDS AppStore, AppStoreTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

\* OpenStore variant for trace replay: if production C++ opened a store without holding the OS lock,
\* or opened despite mid-log corruption or incompatible schema, follow the observed open outcome so the
\* named safety invariant (LockMutex, MidCorruptRefused, SchemaSafe) fires directly instead of Matches.
TraceOpenStore(p, r) ==
    /\ openProc = "none"
    /\ LET k == LogPrefixValidLen(logDur)
           mid == HasMidCorrupt(logDur)
           truncLog == SubSeq(logDur, 1, k)
           snapS == IF snapDur.present THEN snapDur.seq ELSE 0
           snapBad == snapDur.present /\ snapDur.minMaj > ReaderMajor
           logBad == \E i \in 1..Len(truncLog) : truncLog[i].minMaj > ReaderMajor
           badSchema == snapBad \/ logBad
           seqGap == /\ snapDur.present
                     /\ Len(truncLog) > 0
                     /\ truncLog[Len(truncLog)].seq < snapS
           openedAnyway == ~r.refused /\ r.open = p
       IN
       IF lockHolder # p THEN
           IF openedAnyway THEN
               LET baseSt == IF snapDur.present THEN snapDur.state ELSE EmptyState
                   baseHist == IF snapDur.present THEN snapDur.history ELSE <<>>
                   afterSnap == SelectSeq(truncLog, LAMBDA x : x.seq > snapS)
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
           ELSE
               /\ refused' = TRUE
               /\ openProc' = "none"
               /\ UNCHANGED <<lockHolder, failed, diskCorrupted, openedWithMidCorrupt, memState, memSeq, memHistory, pendingTx,
                            logMem, logDur, snapTmp, snapDur, acked, truthTx, watches, crashes, compactions>>
       ELSE IF (mid \/ badSchema) /\ ~seqGap /\ openedAnyway THEN
           LET baseSt == IF snapDur.present THEN snapDur.state ELSE EmptyState
               baseHist == IF snapDur.present THEN snapDur.history ELSE <<>>
               afterSnap == SelectSeq(truncLog, LAMBDA x : x.seq > snapS)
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
       ELSE OpenStore(p)

Step(r) ==
    CASE r.op = "lock"           -> AcquireLock(r.p)
      [] r.op = "unlock"         -> ReleaseLock(r.p)
      [] r.op = "open"           -> TraceOpenStore(r.p, r)
      [] r.op = "begin"          -> /\ openProc = r.p
                                    /\ ~failed
                                    /\ ~pendingTx.present
                                    /\ memSeq' = memSeq
                                    /\ pendingTx' = MakeTx(r.seq, r.ops, r.minMaj, r.minor)
                                    /\ logMem' = Append(logMem, Slot(r.seq, r.ops, r.minMaj, r.minor, TRUE))
                                    /\ watches' = IF r.watchEarly
                                                  THEN Append(watches, [seq |-> r.seq, ops |-> r.ops, durableWhenFired |-> (r.seq \in DurableSeqs)])
                                                  ELSE watches
                                    /\ UNCHANGED <<lockHolder, openProc, failed, refused, diskCorrupted, openedWithMidCorrupt, memState, memHistory,
                                                 logDur, snapTmp, snapDur, acked, truthTx, crashes, compactions>>
      [] r.op = "sync"           -> SyncLog(r.p)
      [] r.op = "syncfail"       -> SyncFail(r.p)
      [] r.op = "compact_write"  -> CompactWriteSnap(r.p)
      [] r.op = "compact_rename" -> CompactRenameSnap(r.p)
      [] r.op = "compact_swap"   -> CompactSwapLog(r.p)
      [] r.op = "crash"          -> IF r.torn THEN CrashTornTail ELSE CrashClean
      [] r.op = "midcorrupt"     -> InjectMidCorrupt
      [] OTHER                   -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.memSeq = memSeq
        /\ r.state = memState
        /\ r.history = memHistory
        /\ r.open = openProc
        /\ r.refused = refused
        /\ r.failed = failed
        /\ r.lock = lockHolder
        /\ r.watches = Len(watches)
        /\ r.hasSnap = snapDur.present
        /\ r.snapSeq = (IF snapDur.present THEN snapDur.seq ELSE 0)
        /\ r.logEmpty = (Len(logDur) = 0)
=============================================================================
