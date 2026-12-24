-------------------------- MODULE AppSyncStoreHalf --------------------------
(* The store half of AppSync (AppSync.tla composes it with AppSyncCmdHalf): the A2 store, its
   compaction, the stream to the wire-2 window (deltaWire, snapWire) and to the wire-1 window
   (oldWire), both windows' replicas, the swap count. It declares only these variables, so no
   action here can read or write the command half: SANY refuses one that tries. The one step the
   halves share, the stream's wires cleared by a new link, is ClearStream, which has no guard. *)
EXTENDS AppSyncBase

CONSTANTS
    Keys,
    MaxTx,
    MaxCompacts,
    MaxSwaps,
    OldWindow  \* TRUE: model the wire-1 window and dedup-only transactions

VARIABLES
    srvSeq, srvFloor, srvStore, srvLog, stagedPending, compacts,
    winApplied, winReplica,
    deltaWire,       \* set of [prev: 0..MaxTx, seq: 1..MaxTx, k: Keys, v: 0..MaxTx]
    snapWire,        \* [present: BOOLEAN, seq: 0..MaxTx, state: [Keys -> 0..MaxTx]]
    badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
    swaps, handover,
    \* the wire-1 window (OldWindow)
    oldApplied, oldReplica,
    oldWire          \* set of [prev, seq, k, v] batches to it; k = NoKey is an empty batch

storeVars == <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, compacts>>
streamVars == <<winApplied, winReplica, deltaWire, snapWire>>
badVars == <<badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted>>
sCtl == <<swaps, handover>>
oldVars == <<oldApplied, oldReplica, oldWire>>
sVars == <<storeVars, streamVars, badVars, sCtl, oldVars>>

InitState == [k \in Keys |-> 0]
NoSnap == [present |-> FALSE, seq |-> 0, state |-> InitState]
Dedup == "dedup"  \* srvLog's key for a dedup-only transaction: it touches nothing a window sees
NoKey == "none"   \* an empty batch's key
IsVis(n) == srvLog[n].k # Dedup
\* The next transaction after a that a window sees, or 0; the last one at or before n, or 0.
NextVis(a) == LET S == {n \in (a + 1)..srvSeq : IsVis(n)} IN IF S = {} THEN 0 ELSE Min(S)
LastVis(n) == LET S == {m \in 1..n : IsVis(m)} IN IF S = {} THEN 0 ELSE Max(S)

StoreTypeOK ==
    /\ srvSeq \in 0..MaxTx
    /\ srvFloor \in 1..(MaxTx + 1)
    /\ winApplied \in 0..MaxTx
    /\ winApplied <= srvSeq
    /\ stagedPending \in BOOLEAN
    /\ compacts \in 0..MaxCompacts
    /\ swaps \in 0..MaxSwaps
    /\ oldApplied \in 0..MaxTx /\ oldApplied <= srvSeq
    /\ ~badOutOfOrder /\ ~badStaleCompacted /\ ~badUncommitted /\ ~badHandoverLoss /\ ~badVersionAccepted

StoreInit ==
    /\ srvSeq = 0 /\ srvFloor = 1 /\ srvStore = InitState /\ srvLog = <<>>
    /\ stagedPending = FALSE /\ compacts = 0
    /\ winApplied = 0 /\ winReplica = InitState
    /\ deltaWire = {} /\ snapWire = NoSnap
    /\ badOutOfOrder = FALSE /\ badStaleCompacted = FALSE /\ badUncommitted = FALSE
    /\ badHandoverLoss = FALSE /\ badVersionAccepted = FALSE
    /\ swaps = 0
    /\ handover = [saved |-> FALSE, seq |-> 0, replica |-> InitState, pending |-> {}]
    /\ oldApplied = 0 /\ oldReplica = InitState /\ oldWire = {}

----------------------------------------------------------------------------
\* Store and stream

StageStoreTx ==
    /\ ~stagedPending /\ srvSeq < MaxTx
    /\ stagedPending' = TRUE
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, compacts, streamVars, badVars, sCtl, oldVars>>

CommitStoreTx ==
    /\ stagedPending /\ srvSeq < MaxTx
    /\ \E k \in Keys:
        LET ns == srvSeq + 1
            entry == [prev |-> LastVis(srvSeq), seq |-> ns, k |-> k, v |-> ns]
        IN /\ srvSeq' = ns
           /\ srvStore' = [srvStore EXCEPT ![k] = ns]
           /\ srvLog' = Append(srvLog, [k |-> k, v |-> ns])
           /\ stagedPending' = FALSE
           /\ deltaWire' = IF Cardinality(deltaWire) < 3 THEN deltaWire \cup {entry} ELSE deltaWire
    /\ UNCHANGED <<srvFloor, compacts, winApplied, winReplica, snapWire, badVars, sCtl, oldVars>>

\* A dedup-only transaction: a command's drained mark or Failed record (never streamed to a wire-2
\* window). Here an environment step; in the code each wire-2 window's commands leave them.
CommitDedupTx ==
    /\ OldWindow /\ ~stagedPending /\ srvSeq < MaxTx
    /\ srvSeq' = srvSeq + 1
    /\ srvLog' = Append(srvLog, [k |-> Dedup, v |-> srvSeq + 1])
    /\ UNCHANGED <<srvFloor, srvStore, stagedPending, compacts, streamVars, badVars, sCtl, oldVars>>

WitnessUncommittedSync ==
    /\ Bug = "uncommittedsync" /\ stagedPending
    /\ badUncommitted' = TRUE
    /\ UNCHANGED <<storeVars, streamVars, badOutOfOrder, badStaleCompacted, badHandoverLoss,
                   badVersionAccepted, sCtl, oldVars>>

CompactStore ==
    /\ compacts < MaxCompacts /\ srvFloor <= srvSeq
    /\ srvFloor' = srvSeq + 1
    /\ compacts' = compacts + 1
    /\ UNCHANGED <<srvSeq, srvStore, srvLog, stagedPending, streamVars, badVars, sCtl, oldVars>>

WindowApplyDelta ==
    /\ \E d \in deltaWire:
        /\ deltaWire' = deltaWire \ {d}
        /\ IF d.prev = winApplied /\ d.seq > winApplied
           THEN /\ winApplied' = d.seq
                /\ winReplica' = [winReplica EXCEPT ![d.k] = d.v]
                /\ UNCHANGED <<badOutOfOrder>>
           ELSE IF Bug = "outoforderseq" /\ d.prev > winApplied
                THEN /\ winApplied' = d.seq
                     /\ winReplica' = [winReplica EXCEPT ![d.k] = d.v]
                     /\ badOutOfOrder' = TRUE
                ELSE UNCHANGED <<winApplied, winReplica, badOutOfOrder>>
    /\ UNCHANGED <<storeVars, snapWire, badStaleCompacted, badUncommitted, badHandoverLoss,
                   badVersionAccepted, sCtl, oldVars>>

ServerResumeCatchUp ==
    /\ winApplied < srvSeq
    /\ IF winApplied + 1 >= srvFloor
       THEN LET ns == NextVis(winApplied)  \* a wire-2 window is never sent a dedup-only transaction
                ent == srvLog[ns]
            IN /\ ns # 0
               /\ deltaWire' = IF Cardinality(deltaWire) < 3
                               THEN deltaWire \cup {[prev |-> winApplied, seq |-> ns, k |-> ent.k, v |-> ent.v]}
                               ELSE deltaWire
               /\ UNCHANGED <<snapWire, badStaleCompacted>>
       ELSE IF Bug = "stalecompacted"
            THEN /\ badStaleCompacted' = TRUE
                 /\ UNCHANGED <<deltaWire, snapWire>>
            ELSE /\ snapWire' = [present |-> TRUE, seq |-> srvSeq, state |-> srvStore]
                 /\ UNCHANGED <<deltaWire, badStaleCompacted>>
    /\ UNCHANGED <<storeVars, winApplied, winReplica, badOutOfOrder, badUncommitted, badHandoverLoss,
                   badVersionAccepted, sCtl, oldVars>>

WindowApplySnapshot ==
    /\ snapWire.present
    /\ snapWire' = NoSnap
    /\ IF snapWire.seq >= winApplied
       THEN /\ winApplied' = snapWire.seq
            /\ winReplica' = snapWire.state
       ELSE UNCHANGED <<winApplied, winReplica>>
    /\ UNCHANGED <<storeVars, deltaWire, badVars, sCtl, oldVars>>

\* A swap with handover keeps the replica (and, in the command half, the pending commands). The
\* "losthandover" witness, which loses both, crosses the halves: AppSync.tla writes it.
Swap ==
    /\ swaps < MaxSwaps
    /\ swaps' = swaps + 1
    /\ UNCHANGED <<storeVars, streamVars, badVars, handover, oldVars>>

IncompatiblePeer ==
    /\ Bug = "versionmismatch"
    /\ badVersionAccepted' = TRUE
    /\ UNCHANGED <<storeVars, streamVars, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, sCtl, oldVars>>

\* A new link (a drop, a restart, a take): the stream's wires are lost. No guard: it can happen
\* at any time, which is what lets each half be checked alone (AppSync.tla, the split).
ClearStream ==
    /\ deltaWire' = {} /\ snapWire' = NoSnap
    /\ UNCHANGED <<storeVars, winApplied, winReplica, badVars, sCtl, oldVars>>

----------------------------------------------------------------------------
\* The wire-1 window (OldWindow), on its own connection to the same store.

\* ServerSync::send_delta_range for an epoch-0 session: every transaction in order, a dedup-only
\* one as an empty batch (count 0), so its batches stay contiguous. Bug "gapped-dedup" steps over
\* it as for a wire-2 window, sending prev = applied with tx past applied + 1, which a wire-1 window
\* refuses; its ResyncRequest restarts the range at the same place, and so on for good.
OldCatchUp ==
    /\ OldWindow /\ oldApplied < srvSeq /\ oldWire = {}  \* one batch in flight: its catch-up is in order
    /\ IF oldApplied + 1 >= srvFloor
       THEN LET ns == oldApplied + 1
                nv == NextVis(oldApplied)
            IN IF IsVis(ns)
               THEN oldWire' = oldWire \cup {[prev |-> oldApplied, seq |-> ns, k |-> srvLog[ns].k, v |-> srvLog[ns].v]}
               ELSE IF Bug = "gapped-dedup"
               THEN /\ nv # 0
                    /\ oldWire' = oldWire \cup {[prev |-> oldApplied, seq |-> nv, k |-> srvLog[nv].k, v |-> srvLog[nv].v]}
               ELSE oldWire' = oldWire \cup {[prev |-> oldApplied, seq |-> ns, k |-> NoKey, v |-> 0]}
       ELSE \* below the floor: a snapshot, taken whole
            /\ oldApplied' = srvSeq /\ oldReplica' = srvStore /\ UNCHANGED oldWire
    /\ IF oldApplied + 1 >= srvFloor THEN UNCHANGED <<oldApplied, oldReplica>> ELSE TRUE
    /\ UNCHANGED <<storeVars, streamVars, badVars, sCtl>>

\* The base WindowSync::handle_delta_batch: only prev = applied and tx = applied + 1 is applied.
OldApplyDelta ==
    /\ \E d \in oldWire:
        /\ oldWire' = oldWire \ {d}
        /\ IF d.prev = oldApplied /\ d.seq = oldApplied + 1
           THEN /\ oldApplied' = d.seq
                /\ oldReplica' = IF d.k = NoKey THEN oldReplica ELSE [oldReplica EXCEPT ![d.k] = d.v]
           ELSE UNCHANGED <<oldApplied, oldReplica>>
    /\ UNCHANGED <<storeVars, streamVars, badVars, sCtl>>

----------------------------------------------------------------------------
\* The store half alone: every one of its steps, and the stream cleared at any time.
StoreNext ==
    \/ StageStoreTx \/ CommitStoreTx \/ CommitDedupTx \/ WitnessUncommittedSync \/ CompactStore
    \/ WindowApplyDelta \/ ServerResumeCatchUp \/ WindowApplySnapshot
    \/ Swap \/ IncompatiblePeer \/ ClearStream
    \/ OldCatchUp \/ OldApplyDelta
StoreSpec == StoreInit /\ [][StoreNext]_sVars

OrderedSeq == ~badOutOfOrder
NoStaleCompactedResume == ~badStaleCompacted
HandoverIntegrity == ~badHandoverLoss
OnlyCommittedSynced == ~badUncommitted
VersionGate == ~badVersionAccepted
ReplicaExact ==
    /\ winApplied <= srvSeq
    /\ (winApplied = srvSeq => winReplica = srvStore)
    /\ (NextVis(winApplied) = 0 => winReplica = srvStore)  \* only dedup-only transactions after it
OldReplicaExact == oldApplied = srvSeq => oldReplica = srvStore
=============================================================================
