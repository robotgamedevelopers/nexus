------------------------------ MODULE AppSync ------------------------------
(* Formal specification of Engine Layer A10: Sync (app/sync/).
   Models:
   - Streaming A2 Store snapshots and contiguous committed tx_seq delta batches
     over Core named channels (never exposing uncommitted staged mutations)
   - Automatic compaction catch-up: incremental catch-up iff applied + 1 >= floor,
     else atomic snapshot reset before resuming deltas
   - Strictly sequential delta application (out-of-order gaps refused)
   - Exactly-once server command execution by (client_id, client_epoch, cmd_seq) across retries,
     link drops, server restarts without handover, window restarts (new epoch), and another
     epoch of the same client_id taking the server session (supersede) or the LRU evicting a record
   - The window's hello as its own message, carrying the acked watermark, which the server may
     receive after commands sent behind it (sync.state and sync.cmd are not ordered); the server
     holds a command it cannot yet judge, and answers OutOfOrder only after a hello; it holds at
     most HoldMax, and past that stops reading sync.cmd until the hello is in (never dropping one)
   - A command's transaction commits, or fails with its outcome recorded durably, or fails with
     the record write failing too (the seq consumed in memory only)
   - Records are erased (supersede, LRU) only when drained: a hello carried a watermark at or
     above the record's last seq
   - Zero-drop Engine swap handover preserving replica + unacked commands
   - Major/min_reader version gate refusing incompatible sync peers
   - (OldWindow) a wire-1 window on another connection to the same store, which takes only a
     contiguous batch (prev = applied, tx = applied + 1) and asks for a resync otherwise, while the
     store also holds dedup-only transactions (a command's drained mark or Failed record), which
     the wire-2 window is never sent (its batches step over them)
   - (QueueFull) the link's queues toward the window filling up (a large snapshot, a slow reader):
     the server's sends then wait in its outbox and it reads no commands, and the window's tick
     must still read what the server sent while its own command send is refused
   - Liveness under fairness (FairSpec): with finitely many link drops, every command the window
     sends is answered and both windows' replicas converge on the store

   Abstractions: sync.cmd is FIFO both ways (the server takes the lowest seq on the wire, the
   window the lowest ack); drained marks come from hellos (the code's CommandWatermark frame is the same update);
   the hello's ServerHello reply and the stream it starts are the store half's.

   The model is two halves that share only the link: AppSyncStoreHalf.tla (the store, the
   streams, both windows' replicas) and AppSyncCmdHalf.tla (the commands, the server session and
   its records, the faults, the outbox). Each declares only its own variables, so SANY refuses an
   action of one half that reads or writes the other. This module composes them: each step is a
   step of one half with the other unchanged, or one of the steps written here that a new link
   takes in both (the command half's part with the store half's ClearStream), or the one reversed
   witness that crosses them (losthandover).

   Bug # "none" activates one reversed witness each (witnesses/), verified by TLC. *)
EXTENDS AppSyncStoreHalf, AppSyncCmdHalf
    \* Bug: "none" | "outoforderseq" | "stalecompacted" | "duplicatecmd" | "losthandover" | "uncommittedsync"
    \*      | "versionmismatch" | "restart-adopts-claim" | "split-commit" | "accept-foreign-hello"
    \*      | "hello-claims-pending" | "failed-keeps-seq" | "cmd-before-hello" | "erase-undrained"
    \*      | "drop-when-full" | "hello-seen-before-reply" | "tick-skips-read" | "gapped-dedup"
    \*      | "no-state-gate" | "unbounded-outbox" | "unbounded-acks" | "run-when-over"
    \*      | "drop-before-hello" | "resend-all"

vars == <<sVars, cVars>>

TypeOK == StoreTypeOK /\ CmdTypeOK

Init == StoreInit /\ CmdInit

\* A step of one half alone.
StoreStep(A) == A /\ UNCHANGED cVars
CmdStep(A) == A /\ UNCHANGED sVars

\* The steps a new link takes: the command half's part, and the stream's wires lost.
SessionTaken == SessionTakenCmd /\ NewLinkCmd /\ ClearStream
ServerRestart == ServerRestartCmd /\ NewLinkCmd /\ ClearStream
Drop == LinkDropCmd /\ NewLinkCmd /\ ClearStream

\* A swap with handover. The reversed witness "losthandover" loses the replica and the pending
\* commands at once: the one step that writes both halves, so it is written here.
SwapHandover ==
    IF Bug = "losthandover"
    THEN /\ swaps < MaxSwaps
         /\ swaps' = swaps + 1
         /\ IF winApplied > 0 \/ winPendingCmds # {}
            THEN /\ winPendingCmds' = {}
                 /\ winReplica' = InitState
                 /\ winApplied' = 0
                 /\ badHandoverLoss' = TRUE
                 /\ winUnsent' = {}
            ELSE UNCHANGED <<winPendingCmds, winReplica, winApplied, badHandoverLoss, winUnsent>>
         /\ UNCHANGED <<storeVars, deltaWire, snapWire, badOutOfOrder, badStaleCompacted, badUncommitted,
                        badVersionAccepted, handover, oldVars, winNextCmd, winNeedsHello, winProbe, wireCmdVars,
                        srvCmdVars, durVars, cCtl, qVars>>
    ELSE StoreStep(Swap)

\* Server and window steps, as fairness names them.
SExec == CmdStep(SExecCmd) \/ (SExecDropCmd /\ ClearStream)
SHello == CmdStep(SHelloCmd) \/ (SHelloOverCap /\ LinkDropCmd /\ NewLinkCmd /\ ClearStream)
WHello == CmdStep(WindowSendHello /\ UNCHANGED qVars)
WFlush == CmdStep(WindowFlush /\ UNCHANGED qVars)
WAck == CmdStep(WindowRecvAck /\ UNCHANGED qVars)
WDrain == CmdStep(WindowDrain)
SCatch == StoreStep(ServerResumeCatchUp)
WDelta == StoreStep(WindowApplyDelta)
WSnap == StoreStep(WindowApplySnapshot)
OldCatch == StoreStep(OldCatchUp)
OldApply == StoreStep(OldApplyDelta)

Next ==
    \/ StoreStep(StageStoreTx \/ CommitStoreTx \/ WitnessUncommittedSync \/ CompactStore \/ CommitDedupTx)
    \/ WDelta \/ SCatch \/ WSnap
    \/ WHello \/ CmdStep(WindowSendCmd /\ UNCHANGED qVars) \/ WFlush \/ WAck \/ CmdStep(PeerHello)
    \/ SHello \/ SExec
    \/ SessionTaken \/ ServerRestart \/ CmdStep(WindowRestart /\ NewLinkCmd) \/ Drop
    \/ CmdStep(EvictRecord /\ UNCHANGED qVars) \/ SwapHandover \/ StoreStep(IncompatiblePeer)
    \/ CmdStep((\E client_id \in {1}, conn \in {2} : ForeignHello(client_id, conn)) /\ UNCHANGED qVars)
    \/ OldCatch \/ OldApply
    \/ CmdStep(FillOut) \/ WDrain

Spec == Init /\ [][Next]_vars

\* Fairness: the server and the window keep taking the steps the code takes on every tick.
FairSpec ==
    /\ Spec
    /\ WF_vars(SExec) /\ WF_vars(SHello) /\ WF_vars(WHello) /\ WF_vars(WFlush) /\ WF_vars(WAck)
    /\ WF_vars(WDrain) /\ WF_vars(SCatch) /\ WF_vars(WDelta) /\ WF_vars(WSnap)
    /\ WF_vars(OldCatch) /\ WF_vars(OldApply)

\* The invariants are each half's (AppSyncStoreHalf.tla, AppSyncCmdHalf.tla); each reads one half.

\* Why each half can be checked alone (AppSyncStore.cfg and AppSyncFullStore.cfg with no commands,
\* AppSync.cfg with no store transactions), with Bug = "none":
\* (1) every step is a step of one half with the other unchanged, or a new link's (SessionTaken,
\*     ServerRestart, Drop, SHello past the outbox cap, and SExec at the ack bound): the
\*     command half's step with the store half's ClearStream. The composition above is written so; Separable checks it on the steps
\*     TLC explores, and StoreAlone and CmdAlone check that each half moves as it does alone. Where
\*     one half is empty they cannot see a step that couples the two, so AppSyncBoth.cfg checks all
\*     three with both halves moving, at the size of their reversed witnesses.
\* (2) no guard of one half reads the other. Inside each half's module SANY refuses such a guard:
\*     the module declares only its own variables. This module sees both halves, and no property here
\*     can see a guard added to a step (it only removes steps); so AppSyncStoreOnly.cfg and
\*     AppSyncCmdOnly.cfg check StoreSpec and CmdSpec in the halves' own modules, where nothing
\*     written here can hide a step.
\* (3) ClearStream has no guard, and Drop (a link drop) has none on the command half either: the
\*     store half's stream can be cleared at any time, so the new-link steps guarded by the command
\*     half (SessionTaken, ServerRestart, SExec at the ack bound) add nothing to what the store half
\*     reaches. Drop must stay unguarded (checked by reading it).
\* Given these, every state reachable with both halves at once is a pair of states each half reaches
\* alone, and every invariant reads one half: checking each half alone at given dimensions is
\* checking both at once at those dimensions, without the product of their states.
\* Each half moves as it does alone (StoreSpec, CmdSpec without their initial states, which Init is).
StoreAlone == [][StoreNext]_sVars
CmdAlone == [][CmdNext]_cVars
StoreHalf == <<storeVars, winApplied, winReplica, badVars, sCtl, oldVars>>
CmdHalf == cVars
StreamCleared == deltaWire' = {} /\ snapWire' = NoSnap
Separable ==
    [][\/ UNCHANGED <<StoreHalf, deltaWire, snapWire>>
       \/ UNCHANGED StoreHalf /\ StreamCleared
       \/ UNCHANGED CmdHalf]_vars

\* Liveness, given finitely many link drops (each one loses the wires, and the window starts over).
\* Only the environment's drops are assumed finite: Drop sets dropBy to "env" (NewLinkCmd), and the
\* server's own drops at the ack bound set it to "server" (WireDrop), so they are never Drop steps
\* and an endless loop of them is a liveness failure, not an assumption.
FinitelyManyDrops == <>[][~Drop]_vars
\* Every command the window sends is answered (no command lost or wedged for good).
CmdsAnswered == FinitelyManyDrops => \A c \in 1..MaxCmd : (c \in winPendingCmds) ~> (c \notin winPendingCmds)
\* Both windows' replicas converge on the store.
WindowsConverge == FinitelyManyDrops => (<>[](winReplica = srvStore) /\ (OldWindow => <>[](oldReplica = srvStore)))
=============================================================================
