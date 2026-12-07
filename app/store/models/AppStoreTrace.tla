--------------------------- MODULE AppStoreTrace ---------------------------
(* Trace validation: binds AppStore.tla to a seeded run of the real C++
   nexus::app::store::Store in app/store/tests/store_walk.cpp. *)
EXTENDS AppStore, AppStoreTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "lock"           -> AcquireLock(r.p)
      [] r.op = "unlock"         -> ReleaseLock(r.p)
      [] r.op = "open"           -> OpenStore(r.p)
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
        /\ r.open = openProc
        /\ r.refused = refused
        /\ r.lock = lockHolder
        /\ r.watches = Len(watches)
=============================================================================
