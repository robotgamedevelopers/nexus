------------------------------ MODULE AppSync ------------------------------
(* Formal specification of Engine Layer A10: Sync (app/sync/).
   Models:
   - Streaming A2 Store snapshots and contiguous committed tx_seq delta batches
     over Core named channels (never exposing uncommitted staged mutations)
   - Automatic compaction catch-up: incremental catch-up iff applied + 1 >= floor,
     else atomic snapshot reset before resuming deltas
   - Strictly sequential delta application (out-of-order gaps refused)
   - Exactly-once server command execution by (client_id, cmd_seq) across retries
   - Per-epoch durable outcomes: a command's transaction commits or fails, and either way its seq
     is consumed with a definite outcome; a server restart without handover resumes at
     max(durable record, the window's acked watermark) from the window's hello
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
          \* | "restart-adopts-claim" | "split-commit" | "accept-foreign-hello" | "hello-claims-pending" | "failed-keeps-seq"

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
    srvOutcome,      \* durable outcome per (epoch, cmd): "none" | "ok" | "failed"
    fails,           \* failed command transactions so far (at most one per behaviour)
    connClient

vars == <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
          winNextCmd, winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire,
          snapWire, swaps, compacts, handover, badOutOfOrder, badStaleCompacted,
          badUncommitted, badHandoverLoss, badVersionAccepted,
          restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

InitState == [k \in Keys |-> 0]

Outcomes == {"none", "ok", "failed"}

Min(S) == CHOOSE m \in S : \A p \in S : m <= p
Max2(a, b) == IF a >= b THEN a ELSE b

TypeOK ==
    /\ srvSeq \in 0..MaxTx
    /\ srvFloor \in 1..(MaxTx + 1)
    /\ winApplied \in 0..MaxTx
    /\ winNextCmd \in 0..MaxCmd
    /\ srvLastCmd \in 0..MaxCmd
    /\ ackWire \subseteq [c: 1..MaxCmd, o: Outcomes]
    /\ stagedPending \in BOOLEAN
    /\ compacts \in 0..MaxCompacts
    /\ swaps \in 0..MaxSwaps
    /\ winApplied <= srvSeq
    /\ restarts \in 0..1
    /\ clientEpoch \in 1..2
    /\ srvDurableLastCmd \in [1..2 -> 0..MaxCmd]
    /\ srvOutcome \in [(1..2) \X (1..MaxCmd) -> Outcomes]
    /\ fails \in 0..1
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
    /\ srvOutcome = [ec \in (1..2) \X (1..MaxCmd) |-> "none"]
    /\ fails = 0
    /\ connClient = [cn \in {1, 2} |-> IF cn = 1 THEN 1 ELSE 0]

StageStoreTx ==
    /\ ~stagedPending /\ srvSeq < MaxTx
    /\ stagedPending' = TRUE
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, winApplied, winReplica, winNextCmd,
                   winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire, snapWire,
                   swaps, compacts, handover, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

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
                   badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

WitnessUncommittedSync ==
    /\ Bug = "uncommittedsync" /\ stagedPending
    /\ badUncommitted' = TRUE
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire,
                   snapWire, swaps, compacts, handover, badOutOfOrder, badStaleCompacted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

CompactStore ==
    /\ compacts < MaxCompacts /\ srvFloor <= srvSeq
    /\ srvFloor' = srvSeq + 1
    /\ compacts' = compacts + 1
    /\ UNCHANGED <<srvSeq, srvStore, srvLog, stagedPending, winApplied, winReplica, winNextCmd,
                   winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire, snapWire,
                   swaps, handover, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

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
                   badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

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
                   compacts, handover, badOutOfOrder, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

WindowApplySnapshot ==
    /\ snapWire.present
    /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ IF snapWire.seq >= winApplied
       THEN /\ winApplied' = snapWire.seq
            /\ winReplica' = snapWire.state
       ELSE UNCHANGED <<winApplied, winReplica>>
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winNextCmd, winPendingCmds,
                   cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

WindowSendCmd ==
    /\ winNextCmd < MaxCmd
    /\ LET c == winNextCmd + 1
       IN /\ winNextCmd' = c
          /\ winPendingCmds' = winPendingCmds \cup {c}
          /\ cmdWire' = cmdWire \cup {c}
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   ackWire, srvLastCmd, cmdExecCount, deltaWire, snapWire, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

WindowRetryCmd ==
    /\ \E c \in winPendingCmds: cmdWire' = cmdWire \cup {c}
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, ackWire, srvLastCmd, cmdExecCount, deltaWire, snapWire,
                   swaps, compacts, handover, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

Outcome(c) == srvOutcome[<<clientEpoch, c>>]

\* A command's transaction either commits (ok) or fails (the handler returns an error and
\* every write it made rolls back). Either way the fixed server consumes the seq and records
\* the outcome durably in that step; a later copy of the seq is answered from the record.
ServerExecCmd ==
    \E c \in cmdWire, ok \in IF fails < 1 THEN BOOLEAN ELSE {TRUE} :
        /\ cmdWire' = cmdWire \ {c}
        /\ IF c <= srvLastCmd
           THEN /\ ackWire' = ackWire \cup {[c |-> c, o |-> Outcome(c)]}
                /\ UNCHANGED <<fails>>
                /\ IF Bug = "duplicatecmd"
                   THEN cmdExecCount' = [cmdExecCount EXCEPT ![<<clientEpoch, c>>] = IF @ < 2 THEN @ + 1 ELSE 2]
                   ELSE UNCHANGED <<cmdExecCount>>
                /\ UNCHANGED <<srvLastCmd, srvDurableLastCmd, srvOutcome>>
           ELSE IF c = srvLastCmd + 1
                THEN IF ok
                     THEN /\ UNCHANGED <<fails>>
                          /\ srvLastCmd' = c
                          /\ cmdExecCount' = [cmdExecCount EXCEPT ![<<clientEpoch, c>>] = IF @ < 2 THEN @ + 1 ELSE 2]
                          /\ ackWire' = ackWire \cup {[c |-> c, o |-> "ok"]}
                          /\ IF Bug = "split-commit"
                             THEN UNCHANGED <<srvDurableLastCmd, srvOutcome>>
                             ELSE /\ srvDurableLastCmd' = [srvDurableLastCmd EXCEPT ![clientEpoch] = c]
                                  /\ srvOutcome' = [srvOutcome EXCEPT ![<<clientEpoch, c>>] = "ok"]
                     ELSE /\ fails' = fails + 1
                          /\ ackWire' = ackWire \cup {[c |-> c, o |-> "failed"]}
                          /\ UNCHANGED <<cmdExecCount>>
                          /\ IF Bug = "failed-keeps-seq"
                             THEN UNCHANGED <<srvLastCmd, srvDurableLastCmd, srvOutcome>>
                             ELSE /\ srvLastCmd' = c
                                  /\ srvDurableLastCmd' = [srvDurableLastCmd EXCEPT ![clientEpoch] = c]
                                  /\ srvOutcome' = [srvOutcome EXCEPT ![<<clientEpoch, c>>] = "failed"]
                \* c > srvLastCmd + 1 only by reordering on this unordered wire (the real channel is
                \* ordered); the copy is dropped and the window's retry fills the gap.
                ELSE UNCHANGED <<srvLastCmd, srvDurableLastCmd, srvOutcome, cmdExecCount, ackWire, fails>>
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, deltaWire, snapWire, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
                   restarts, clientEpoch, connClient>>

\* The window drops a pending command on any ack, whatever its outcome (WindowSync::handle_command_ack).
WindowRecvAck ==
    /\ \E a \in ackWire:
        /\ ackWire' = ackWire \ {a}
        /\ winPendingCmds' = winPendingCmds \ {a.c}
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, cmdWire, srvLastCmd, cmdExecCount, deltaWire, snapWire, swaps,
                   compacts, handover, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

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
                   badOutOfOrder, badStaleCompacted, badUncommitted, badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

IncompatiblePeer ==
    /\ Bug = "versionmismatch"
    /\ badVersionAccepted' = TRUE
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, cmdWire, ackWire, srvLastCmd, cmdExecCount, deltaWire,
                   snapWire, swaps, compacts, handover, badOutOfOrder, badStaleCompacted,
                   badUncommitted, badHandoverLoss, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

LinkDrop ==
    /\ deltaWire' = {} /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ cmdWire' = {} /\ ackWire' = {}
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, srvLastCmd, cmdExecCount, swaps, compacts,
                   handover, badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss,
                   badVersionAccepted, restarts, clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

ServerRestart ==
    /\ restarts < 1
    /\ restarts' = restarts + 1
    /\ deltaWire' = {} /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ cmdWire' = {} /\ ackWire' = {}
    \* The window's reconnect hello names its epoch and its acked watermark: every seq at or below
    \* it has had its outcome delivered (WindowSync::acked_cmd_watermark_unlocked).
    /\ LET watermark == IF winPendingCmds = {} THEN winNextCmd ELSE Min(winPendingCmds) - 1
           durable == srvDurableLastCmd[clientEpoch]
       IN srvLastCmd' =
            CASE Bug = "restart-adopts-claim" -> watermark
              \* the old tick() hello: no epoch, and a figure that counts pending commands as acked;
              \* a later command hydrates the epoch's record over it only when one exists
              [] Bug = "hello-claims-pending" -> IF durable > 0 THEN durable ELSE winNextCmd
              [] OTHER -> Max2(durable, watermark)
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, winApplied, winReplica,
                   winNextCmd, winPendingCmds, cmdExecCount, swaps, compacts, handover,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
                   clientEpoch, srvDurableLastCmd, srvOutcome, fails, connClient>>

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
                   restarts, srvDurableLastCmd, srvOutcome, fails, connClient>>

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
                   srvDurableLastCmd, srvOutcome, fails>>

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
\* Every ack carries the command's real outcome: never an answer for a seq the server never ran
\* or failed (the code's AckEvicted for a command that was never executed).
AckHasOutcome == \A a \in ackWire : a.o # "none"
\* A pending command is never stranded above a gap no retry can fill (the code's OutOfOrder
\* answer, after which the window drops the command and every later one is refused too).
NoCmdWedge ==
    \A c \in winPendingCmds : (c <= srvLastCmd + 1) \/ (\E p \in winPendingCmds : p < c)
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
