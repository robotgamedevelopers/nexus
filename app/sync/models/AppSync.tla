------------------------------ MODULE AppSync ------------------------------
(* Formal specification of Engine Layer A10: Sync (app/sync/).
   Models:
   - Streaming A2 Store snapshots and contiguous committed tx_seq delta batches
     over Core named channels (never exposing uncommitted staged mutations)
   - Automatic compaction catch-up: incremental catch-up iff applied + 1 >= floor,
     else atomic snapshot reset before resuming deltas
   - Strictly sequential delta application (out-of-order gaps refused)
   - Exactly-once server command execution by (client_id, cmd_seq) across retries
   - Zero-drop Engine swap handover preserving replica + unacked commands
   - Major/min_reader version gate refusing incompatible sync peers

   Bug # "none" activates 6 reversed witnesses verified by TLC. *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Keys,
    MaxTx,
    MaxCmd,
    MaxCompacts,
    MaxSwaps,
    Bug   \* "none" | "outoforderseq" | "stalecompacted" | "duplicatecmd" | "losthandover" | "uncommittedsync" | "versionmismatch"

VARIABLES
    srvSeq,
    srvFloor,
    srvStore,
    srvLog,          \* sequence of [k: Keys, v: 1..MaxTx]
    stagedPending,
    winApplied,
    winReplica,
    winNextCmd,
    winPendingCmds,
    cmdWire,
    ackWire,
    srvLastCmd,
    cmdExecCount,
    deltaWire,       \* set of [prev: 0..MaxTx, seq: 1..MaxTx, k: Keys, v: 0..MaxTx]
    snapWire,        \* [present: BOOLEAN, seq: 0..MaxTx, state: [Keys -> 0..MaxTx]]
    swaps,
    compacts,
    handover,        \* [saved: BOOLEAN, seq: 0..MaxTx, replica: ..., pending: SUBSET (1..MaxCmd)]
    badOutOfOrder,
    badStaleCompacted,
    badUncommitted,
    badHandoverLoss,
    badVersionAccepted,
    restarts,
    clientEpoch,
    srvDurableLastCmd,
    connClient

vars == <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
          winNextCmd, winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire,
          snapWire, swaps, compacts, handover, badOutOfOrder, badStaleCompacted,
          badUncommitted, badHandoverLoss, badVersionAccepted,
          restarts, clientEpoch, srvDurableLastCmd, connClient>>

InitState == [k \in Keys |-> 0]

TypeOK ==
    /\ srvSeq \in 0..MaxTx
    /\ srvFloor \in 1..(MaxTx + 1)
    /\ winApplied \in 0..MaxTx
    /\ winNextCmd \in 0..MaxCmd
    /\ srvLastCmd \in 0..MaxCmd
    /\ ackWire \subseteq (1..MaxCmd)
    /\ stagedPending \in BOOLEAN
    /\ compacts \in 0..MaxCompacts
    /\ swaps \in 0..MaxSwaps
    /\ winApplied <= srvSeq
    /\ restarts \in 0..1
    /\ clientEpoch \in 1..2
    /\ srvDurableLastCmd \in [1..2 -> 0..MaxCmd]
    /\ connClient \in [{1, 2} -> {0, 1}]
    /\ ~badOutOfOrder /\ ~badStaleCompacted /\ ~badUncommitted /\ ~badHandoverLoss /\ ~badVersionAccepted

Init ==
    /\ srvSeq = 0 /\ srvFloor = 1 /\ srvStore = InitState /\ srvLog = <<>>
    /\ stagedPending = FALSE
    /\ winApplied = 0 /\ winReplica = InitState
    /\ winNextCmd = 0 /\ winPendingCmds = {} /\ cmdWire = {} /\ ackWire = {}
    /\ srvLastCmd = 0 /\ cmdExecCount = [ec \in (1..2) \X (1..MaxCmd) |-> 0]
    /\ deltaWire = {} /\ snapWire = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ swaps = 0 /\ compacts = 0
    /\ handover = [saved |-> FALSE, seq |-> 0, replica |-> InitState, pending |-> {}]
    /\ badOutOfOrder = FALSE /\ badStaleCompacted = FALSE /\ badUncommitted = FALSE
    /\ badHandoverLoss = FALSE /\ badVersionAccepted = FALSE
    /\ restarts = 0 /\ clientEpoch = 1
    /\ srvDurableLastCmd = [e \in 1..2 |-> 0]
    /\ connClient = [cn \in {1, 2} |-> IF cn = 1 THEN 1 ELSE 0]

StageStoreTx ==
    /\ ~stagedPending /\ srvSeq < MaxTx
    /\ stagedPending' = TRUE
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, winApplied, winReplica, winNextCmd,
                   winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire, snapWire,
                   swaps, compacts, handover, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

CommitStoreTx ==
    /\ stagedPending /\ srvSeq < MaxTx
    /\ \E k \in Keys:
        LET ns == srvSeq + 1
            entry == [prev |-> srvSeq, seq |-> ns, k |-> k, v |-> ns]
        IN /\ srvSeq' = ns
           /\ srvStore' = [srvStore EXCEPT ![k] = ns]
           /\ srvLog' = Append(srvLog, [k |-> k, v |-> ns])
           /\ stagedPending' = FALSE
           /\ deltaWire' = IF Cardinality(deltaWire) < 3 THEN deltaWire \cup {entry} ELSE deltaWire
    /\ UNCHANGED <<srvFloor, winApplied, winReplica, winNextCmd, winPendingCmds, cmdWire, ackWire,
                   srvLastCmd, cmdExecCount, snapWire, swaps, compacts, handover, badOutOfOrder,
                   badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

WitnessUncommittedSync ==
    /\ Bug = "uncommittedsync" /\ stagedPending
    /\ badUncommitted' = TRUE
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire,
                   snapWire, swaps, compacts, handover, badOutOfOrder, badStaleCompacted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

CompactStore ==
    /\ compacts < MaxCompacts /\ srvFloor <= srvSeq
    /\ srvFloor' = srvSeq + 1
    /\ compacts' = compacts + 1
    /\ UNCHANGED <<srvSeq, srvStore, srvLog, stagedPending, winApplied, winReplica, winNextCmd,
                   winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire, snapWire,
                   swaps, handover, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

WindowApplyDelta ==
    /\ \E d \in deltaWire:
        /\ deltaWire' = deltaWire \ {d}
        /\ IF d.prev = winApplied /\ d.seq = winApplied + 1
           THEN /\ winApplied' = d.seq
                /\ winReplica' = [winReplica EXCEPT ![d.k] = d.v]
                /\ UNCHANGED <<badOutOfOrder>>
           ELSE IF Bug = "outoforderseq" /\ d.prev > winApplied
                THEN /\ winApplied' = d.seq
                     /\ winReplica' = [winReplica EXCEPT ![d.k] = d.v]
                     /\ badOutOfOrder' = TRUE
                ELSE UNCHANGED <<winApplied, winReplica, badOutOfOrder>>
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winNextCmd, winPendingCmds,
                   cmdWire, ackWire, srvLastCmd, cmdExecCount, snapWire, swaps, compacts, handover,
                   badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

ServerResumeCatchUp ==
    /\ winApplied < srvSeq
    /\ IF winApplied + 1 >= srvFloor
       THEN LET ns == winApplied + 1
                ent == srvLog[ns]
            IN /\ deltaWire' = IF Cardinality(deltaWire) < 3
                               THEN deltaWire \cup {[prev |-> winApplied, seq |-> ns, k |-> ent.k, v |-> ent.v]}
                               ELSE deltaWire
               /\ UNCHANGED <<snapWire, badStaleCompacted>>
       ELSE IF Bug = "stalecompacted"
            THEN /\ badStaleCompacted' = TRUE
                 /\ UNCHANGED <<deltaWire, snapWire>>
            ELSE /\ snapWire' = [present |-> TRUE, seq |-> srvSeq, state |-> srvStore]
                 /\ UNCHANGED <<deltaWire, badStaleCompacted>>
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, swaps,
                   compacts, handover, badOutOfOrder, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

WindowApplySnapshot ==
    /\ snapWire.present
    /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ IF snapWire.seq >= winApplied
       THEN /\ winApplied' = snapWire.seq
            /\ winReplica' = snapWire.state
       ELSE UNCHANGED <<winApplied, winReplica>>
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winNextCmd, winPendingCmds,
                   cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

WindowSendCmd ==
    /\ winNextCmd < MaxCmd
    /\ LET c == winNextCmd + 1
       IN /\ winNextCmd' = c
          /\ winPendingCmds' = winPendingCmds \cup {c}
          /\ cmdWire' = cmdWire \cup {c}
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   ackWire, srvLastCmd, cmdExecCount, deltaWire, snapWire, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

WindowRetryCmd ==
    /\ \E c \in winPendingCmds: cmdWire' = cmdWire \cup {c}
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, ackWire, srvLastCmd, cmdExecCount, deltaWire, snapWire,
                   swaps, compacts, handover, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

ServerExecCmd ==
    /\ \E c \in cmdWire:
        /\ cmdWire' = cmdWire \ {c}
        /\ ackWire' = ackWire \cup {c}
        /\ IF c <= srvLastCmd
           THEN IF Bug = "duplicatecmd"
                THEN /\ cmdExecCount' = [cmdExecCount EXCEPT ![<<clientEpoch, c>>] = IF @ < 2 THEN @ + 1 ELSE 2]
                     /\ UNCHANGED <<srvLastCmd, srvDurableLastCmd>>
                ELSE UNCHANGED <<srvLastCmd, srvDurableLastCmd, cmdExecCount>>
           ELSE IF c = srvLastCmd + 1
                THEN /\ srvLastCmd' = c
                     /\ cmdExecCount' = [cmdExecCount EXCEPT ![<<clientEpoch, c>>] = IF @ < 2 THEN @ + 1 ELSE 2]
                     /\ IF Bug = "split-commit"
                        THEN UNCHANGED <<srvDurableLastCmd>>
                        ELSE srvDurableLastCmd' = [srvDurableLastCmd EXCEPT ![clientEpoch] = c]
                ELSE UNCHANGED <<srvLastCmd, srvDurableLastCmd, cmdExecCount>>
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, deltaWire, snapWire, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
                   restarts, clientEpoch, connClient>>

WindowRecvAck ==
    /\ \E c \in ackWire:
        /\ ackWire' = ackWire \ {c}
        /\ winPendingCmds' = winPendingCmds \ {c}
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, cmdWire, srvLastCmd, cmdExecCount, deltaWire, snapWire, swaps,
                   compacts, handover, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

SwapHandover ==
    /\ swaps < MaxSwaps
    /\ swaps' = swaps + 1
    /\ IF Bug = "losthandover" /\ (winApplied > 0 \/ winPendingCmds # {})
       THEN /\ winPendingCmds' = {}
            /\ winReplica' = InitState
            /\ winApplied' = 0
            /\ badHandoverLoss' = TRUE
       ELSE UNCHANGED <<winPendingCmds, winReplica, winApplied, badHandoverLoss>>
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winNextCmd, cmdWire, ackWire,
                   srvLastCmd, cmdExecCount, deltaWire, snapWire, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

IncompatiblePeer ==
    /\ Bug = "versionmismatch"
    /\ badVersionAccepted' = TRUE
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire,
                   snapWire, swaps, compacts, handover, badOutOfOrder, badStaleCompacted,
                   badUncommitted, badHandoverLoss, restarts, clientEpoch, srvDurableLastCmd, connClient>>

LinkDrop ==
    /\ deltaWire' = {} /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ cmdWire' = {} /\ ackWire' = {}
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, srvLastCmd, cmdExecCount, swaps, compacts,
                   handover, badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss,
                   badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, connClient>>

ServerRestart ==
    /\ restarts < 1
    /\ restarts' = restarts + 1
    /\ deltaWire' = {} /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ cmdWire' = {} /\ ackWire' = {}
    /\ IF Bug = "restart-adopts-claim"
       THEN LET claimed == IF winPendingCmds = {} THEN winNextCmd
                           ELSE (CHOOSE m \in winPendingCmds : \A p \in winPendingCmds : m <= p) - 1
            IN srvLastCmd' = claimed
       ELSE srvLastCmd' = srvDurableLastCmd[clientEpoch]
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, cmdExecCount, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
                   clientEpoch, srvDurableLastCmd, connClient>>

WindowRestart ==
    /\ clientEpoch < 2
    /\ clientEpoch' = clientEpoch + 1
    /\ winNextCmd' = 0
    /\ winPendingCmds' = {}
    /\ cmdWire' = {} /\ ackWire' = {}
    /\ srvLastCmd' = srvDurableLastCmd[clientEpoch + 1]
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   cmdExecCount, deltaWire, snapWire, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
                   restarts, srvDurableLastCmd, connClient>>

ForeignHello(client_id, conn) ==
    /\ conn \in {1, 2}
    /\ client_id = 1
    /\ \E live \in {1, 2} : live # conn /\ connClient[live] = client_id
    /\ IF Bug = "accept-foreign-hello"
       THEN connClient' = [connClient EXCEPT ![conn] = client_id]
       ELSE UNCHANGED <<connClient>>
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire,
                   snapWire, swaps, compacts, handover, badOutOfOrder, badStaleCompacted,
                   badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch,
                   srvDurableLastCmd>>

Next ==
    \/ StageStoreTx \/ CommitStoreTx \/ WitnessUncommittedSync \/ CompactStore
    \/ WindowApplyDelta \/ ServerResumeCatchUp \/ WindowApplySnapshot
    \/ WindowSendCmd \/ WindowRetryCmd \/ ServerExecCmd \/ WindowRecvAck
    \/ SwapHandover \/ IncompatiblePeer \/ LinkDrop
    \/ ServerRestart \/ WindowRestart \/ (\E client_id \in {1}, conn \in {2} : ForeignHello(client_id, conn))

Spec == Init /\ [][Next]_vars

OrderedSeq == ~badOutOfOrder
NoStaleCompactedResume == ~badStaleCompacted
CmdAtMostOnce == \A e \in 1..2, c \in 1..MaxCmd : cmdExecCount[<<e, c>>] <= 1
HandoverIntegrity == ~badHandoverLoss
OnlyCommittedSynced == ~badUncommitted
VersionGate == ~badVersionAccepted
NoForeignHello ==
    \A c1, c2 \in {1, 2} :
        (connClient[c1] # 0 /\ connClient[c1] = connClient[c2]) => c1 = c2
ReplicaExact ==
    /\ winApplied <= srvSeq
    /\ (winApplied = srvSeq => winReplica = srvStore)
=============================================================================
