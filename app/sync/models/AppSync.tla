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

   Abstractions: sync.cmd is FIFO both ways (the server takes the lowest seq on the wire, the
   window the lowest ack); drained marks come from hellos (the code's CommandWatermark frame is the same update);
   the hello's ServerHello reply and the stream it starts are the store half below.

   Bug # "none" activates one reversed witness each (witnesses/), verified by TLC. *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Keys,
    MaxTx,
    MaxCmd,
    MaxCompacts,
    MaxSwaps,
    Bug   \* "none" | "outoforderseq" | "stalecompacted" | "duplicatecmd" | "losthandover" | "uncommittedsync"
          \* | "versionmismatch" | "restart-adopts-claim" | "split-commit" | "accept-foreign-hello"
          \* | "hello-claims-pending" | "failed-keeps-seq" | "cmd-before-hello" | "erase-undrained"
          \* | "drop-when-full"

VARIABLES
    \* store and stream
    srvSeq, srvFloor, srvStore, srvLog, stagedPending, compacts,
    winApplied, winReplica,
    deltaWire,       \* set of [prev: 0..MaxTx, seq: 1..MaxTx, k: Keys, v: 0..MaxTx]
    snapWire,        \* [present: BOOLEAN, seq: 0..MaxTx, state: [Keys -> 0..MaxTx]]
    badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
    \* window command state
    winNextCmd, winPendingCmds,
    winNeedsHello,   \* a hello is due; nothing is sent on sync.cmd before it
    winUnsent,       \* pending seqs not yet sent on this link (all of them after a reconnect)
    \* wires
    cmdWire,         \* set of seqs on sync.cmd
    ackWire,         \* set of [c, o]: the CommandAck for seq c with outcome o
    helloWire,       \* -1, or the watermark of the hello on sync.state
    \* server session for this client_id (in memory)
    srvKnown,        \* "none" | "cmd" (entered by a command, no hello yet) | "hello"
    srvLastCmd,
    srvMemFailed,    \* a seq consumed as Failed in memory only (its record write failed), or 0
    srvHeld,         \* seqs read off sync.cmd and held before the hello (ServerSync's parked)
    cmdExecCount,
    \* durable, per epoch
    srvDurableLastCmd, srvOutcome, srvDrained,
    \* bounds and the rest
    fails, restarts, takes, clientEpoch, swaps, handover, connClient

storeVars == <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, compacts>>
streamVars == <<winApplied, winReplica, deltaWire, snapWire>>
badVars == <<badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted>>
winCmdVars == <<winNextCmd, winPendingCmds, winNeedsHello, winUnsent>>
wireCmdVars == <<cmdWire, ackWire, helloWire>>
srvCmdVars == <<srvKnown, srvLastCmd, srvMemFailed, srvHeld, cmdExecCount>>
durVars == <<srvDurableLastCmd, srvOutcome, srvDrained>>
ctlVars == <<fails, restarts, takes, clientEpoch, swaps, handover, connClient>>
cmdVars == <<winCmdVars, wireCmdVars, srvCmdVars, durVars>>

vars == <<storeVars, streamVars, badVars, cmdVars, ctlVars>>

InitState == [k \in Keys |-> 0]
Epochs == 1..2
Outcomes == {"none", "ok", "failed", "outoforder"}
Min(S) == CHOOSE m \in S : \A p \in S : m <= p
\* ServerOptions::max_parked_cmds_per_client (and its byte bound), at its least that still holds.
HoldMax == 1
Max2(a, b) == IF a >= b THEN a ELSE b

\* The window's acked watermark: every seq at or below it has had its outcome delivered.
Watermark == IF winPendingCmds = {} THEN winNextCmd ELSE Min(winPendingCmds) - 1
Outcome(c) == srvOutcome[<<clientEpoch, c>>]
Drained(e) == srvDrained[e] >= srvDurableLastCmd[e]

TypeOK ==
    /\ srvSeq \in 0..MaxTx
    /\ srvFloor \in 1..(MaxTx + 1)
    /\ winApplied \in 0..MaxTx
    /\ winApplied <= srvSeq
    /\ stagedPending \in BOOLEAN
    /\ compacts \in 0..MaxCompacts
    /\ swaps \in 0..MaxSwaps
    /\ winNextCmd \in 0..MaxCmd
    /\ winPendingCmds \subseteq 1..MaxCmd
    /\ winNeedsHello \in BOOLEAN
    /\ winUnsent \subseteq winPendingCmds
    /\ cmdWire \subseteq 1..MaxCmd
    /\ ackWire \subseteq [c: 1..MaxCmd, o: Outcomes]
    /\ helloWire \in -1..MaxCmd
    /\ srvKnown \in {"none", "cmd", "hello"}
    /\ srvLastCmd \in 0..MaxCmd
    /\ srvMemFailed \in 0..MaxCmd
    /\ srvHeld \subseteq 1..MaxCmd
    /\ srvDurableLastCmd \in [Epochs -> 0..MaxCmd]
    /\ srvOutcome \in [Epochs \X (1..MaxCmd) -> Outcomes]
    /\ srvDrained \in [Epochs -> 0..MaxCmd]
    /\ fails \in 0..1 /\ restarts \in 0..1 /\ takes \in 0..1
    /\ clientEpoch \in Epochs
    /\ connClient \in [{1, 2} -> {0, 1}]
    /\ ~badOutOfOrder /\ ~badStaleCompacted /\ ~badUncommitted /\ ~badHandoverLoss /\ ~badVersionAccepted

Init ==
    /\ srvSeq = 0 /\ srvFloor = 1 /\ srvStore = InitState /\ srvLog = <<>>
    /\ stagedPending = FALSE /\ compacts = 0
    /\ winApplied = 0 /\ winReplica = InitState
    /\ deltaWire = {} /\ snapWire = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ badOutOfOrder = FALSE /\ badStaleCompacted = FALSE /\ badUncommitted = FALSE
    /\ badHandoverLoss = FALSE /\ badVersionAccepted = FALSE
    /\ winNextCmd = 0 /\ winPendingCmds = {} /\ winNeedsHello = TRUE /\ winUnsent = {}
    /\ cmdWire = {} /\ ackWire = {} /\ helloWire = -1
    /\ srvKnown = "none" /\ srvLastCmd = 0 /\ srvMemFailed = 0 /\ srvHeld = {}
    /\ cmdExecCount = [ec \in Epochs \X (1..MaxCmd) |-> 0]
    /\ srvDurableLastCmd = [e \in Epochs |-> 0]
    /\ srvOutcome = [ec \in Epochs \X (1..MaxCmd) |-> "none"]
    /\ srvDrained = [e \in Epochs |-> 0]
    /\ fails = 0 /\ restarts = 0 /\ takes = 0 /\ clientEpoch = 1 /\ swaps = 0
    /\ handover = [saved |-> FALSE, seq |-> 0, replica |-> InitState, pending |-> {}]
    /\ connClient = [cn \in {1, 2} |-> IF cn = 1 THEN 1 ELSE 0]

----------------------------------------------------------------------------
\* Store and stream

StageStoreTx ==
    /\ ~stagedPending /\ srvSeq < MaxTx
    /\ stagedPending' = TRUE
    /\ UNCHANGED <<srvSeq, srvFloor, srvStore, srvLog, compacts, streamVars, badVars, cmdVars, ctlVars>>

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
    /\ UNCHANGED <<srvFloor, compacts, winApplied, winReplica, snapWire, badVars, cmdVars, ctlVars>>

WitnessUncommittedSync ==
    /\ Bug = "uncommittedsync" /\ stagedPending
    /\ badUncommitted' = TRUE
    /\ UNCHANGED <<storeVars, streamVars, badOutOfOrder, badStaleCompacted, badHandoverLoss,
                   badVersionAccepted, cmdVars, ctlVars>>

CompactStore ==
    /\ compacts < MaxCompacts /\ srvFloor <= srvSeq
    /\ srvFloor' = srvSeq + 1
    /\ compacts' = compacts + 1
    /\ UNCHANGED <<srvSeq, srvStore, srvLog, stagedPending, streamVars, badVars, cmdVars, ctlVars>>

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
    /\ UNCHANGED <<storeVars, snapWire, badStaleCompacted, badUncommitted, badHandoverLoss,
                   badVersionAccepted, cmdVars, ctlVars>>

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
    /\ UNCHANGED <<storeVars, winApplied, winReplica, badOutOfOrder, badUncommitted, badHandoverLoss,
                   badVersionAccepted, cmdVars, ctlVars>>

WindowApplySnapshot ==
    /\ snapWire.present
    /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ IF snapWire.seq >= winApplied
       THEN /\ winApplied' = snapWire.seq
            /\ winReplica' = snapWire.state
       ELSE UNCHANGED <<winApplied, winReplica>>
    /\ UNCHANGED <<storeVars, deltaWire, badVars, cmdVars, ctlVars>>

----------------------------------------------------------------------------
\* Commands

\* WindowSync::send_hello_unlocked: the hello carries the acked watermark (bug: the old tick()
\* hello, whose figure counted pending commands as acked).
WindowSendHello ==
    /\ winNeedsHello
    /\ winNeedsHello' = FALSE
    /\ helloWire' = IF Bug = "hello-claims-pending" THEN winNextCmd ELSE Watermark
    /\ UNCHANGED <<winNextCmd, winPendingCmds, winUnsent, cmdWire, ackWire, srvCmdVars, durVars,
                   storeVars, streamVars, badVars, ctlVars>>

\* send_command queues the seq; flush_pending_commands sends every unsent pending seq, in order
\* (the server takes the lowest first), and sends nothing while a hello is due.
WindowSendCmd ==
    /\ winNextCmd < MaxCmd
    /\ LET c == winNextCmd + 1
       IN /\ winNextCmd' = c
          /\ winPendingCmds' = winPendingCmds \cup {c}
          /\ IF winNeedsHello
             THEN /\ winUnsent' = winUnsent \cup {c}
                  /\ UNCHANGED cmdWire
             ELSE /\ cmdWire' = cmdWire \cup winUnsent \cup {c}
                  /\ winUnsent' = {}
    /\ UNCHANGED <<winNeedsHello, ackWire, helloWire, srvCmdVars, durVars,
                   storeVars, streamVars, badVars, ctlVars>>

\* tick(): after the hello, the pending seqs a reconnect marked unsent go out, in order.
WindowFlush ==
    /\ ~winNeedsHello /\ winUnsent # {}
    /\ cmdWire' = cmdWire \cup winUnsent
    /\ winUnsent' = {}
    /\ UNCHANGED <<winNextCmd, winPendingCmds, winNeedsHello, ackWire, helloWire, srvCmdVars, durVars,
                   storeVars, streamVars, badVars, ctlVars>>

\* The window drops a pending command on any ack, whatever its outcome (handle_command_ack).
\* sync.cmd is one ordered stream and the server answers in seq order, so acks arrive lowest
\* first and a link drop loses only a suffix: the pending seqs are always the top of the range.
WindowRecvAck ==
    /\ \E a \in ackWire:
        /\ \A b \in ackWire : a.c <= b.c
        /\ ackWire' = ackWire \ {a}
        /\ winPendingCmds' = winPendingCmds \ {a.c}
        /\ winUnsent' = winUnsent \ {a.c}
    /\ UNCHANGED <<winNextCmd, winNeedsHello, cmdWire, helloWire, srvCmdVars, durVars,
                   storeVars, streamVars, badVars, ctlVars>>

\* ServerSync::handle_hello -> enter_epoch_unlocked: a session new to this server starts from the
\* epoch's durable record; on every hello, last = max(last, watermark), and the record is drained
\* up to the watermark. Bugs: "restart-adopts-claim" takes the watermark over the record;
\* "cmd-before-hello" ignores the watermark when a command entered the epoch first. The held
\* commands are then judged, lowest first: they go back ahead of the rest of sync.cmd.
ServerRecvHello ==
    /\ helloWire # -1
    /\ LET wm == helloWire
           e == clientEpoch
           base == IF srvKnown = "none" THEN srvDurableLastCmd[e] ELSE srvLastCmd
       IN /\ srvLastCmd' = CASE Bug = "restart-adopts-claim" /\ srvKnown = "none" -> wm
                             [] Bug = "cmd-before-hello" /\ srvKnown = "cmd" -> base
                             [] OTHER -> Max2(base, wm)
          /\ srvDrained' = [srvDrained EXCEPT ![e] = Max2(@, wm)]
    /\ helloWire' = -1
    /\ srvKnown' = "hello"
    /\ srvMemFailed' = IF srvKnown = "none" THEN 0 ELSE srvMemFailed
    /\ cmdWire' = cmdWire \cup srvHeld
    /\ srvHeld' = {}
    /\ UNCHANGED <<winCmdVars, ackWire, cmdExecCount, srvDurableLastCmd, srvOutcome,
                   storeVars, streamVars, badVars, ctlVars>>

\* ServerSync::handle_command on the lowest seq on sync.cmd. A session new to this server is
\* entered from the durable record ("cmd"). A command ahead of last + 1 before any hello is held
\* (srvHeld) until the hello's watermark is in; with HoldMax held, the server stops reading
\* sync.cmd (the command stays on the wire, and so does all behind it). After a hello it is
\* answered OutOfOrder, which the window takes as final. Bugs: "cmd-before-hello" answers it
\* OutOfOrder at once; "drop-when-full" drops it unanswered past the bound.
ServerExecCmd ==
    /\ cmdWire # {}
    /\ LET c == Min(cmdWire)
           e == clientEpoch
           entering == srvKnown = "none"
           known == IF entering THEN "cmd" ELSE srvKnown
           last == IF entering THEN srvDurableLastCmd[e] ELSE srvLastCmd
           memF == IF entering THEN 0 ELSE srvMemFailed
           Exec == [cmdExecCount EXCEPT ![<<e, c>>] = IF @ < 2 THEN @ + 1 ELSE 2]
       IN \/ /\ c <= last
             /\ cmdWire' = cmdWire \ {c}
             /\ ackWire' = ackWire \cup {[c |-> c, o |-> IF c = memF THEN "failed" ELSE Outcome(c)]}
             /\ cmdExecCount' = IF Bug = "duplicatecmd" THEN Exec ELSE cmdExecCount
             /\ srvKnown' = known /\ srvLastCmd' = last /\ srvMemFailed' = memF
             /\ UNCHANGED <<durVars, fails, srvHeld>>
          \* commits
          \/ /\ c = last + 1
             /\ cmdWire' = cmdWire \ {c}
             /\ ackWire' = ackWire \cup {[c |-> c, o |-> "ok"]}
             /\ cmdExecCount' = Exec
             /\ srvKnown' = known /\ srvLastCmd' = c
             \* the record written is the whole session, so a memory-only Failed ack becomes durable
             /\ IF Bug = "split-commit"
                THEN /\ srvMemFailed' = memF
                     /\ UNCHANGED <<srvDurableLastCmd, srvOutcome>>
                ELSE /\ srvMemFailed' = 0
                     /\ srvDurableLastCmd' = [srvDurableLastCmd EXCEPT ![e] = c]
                     /\ srvOutcome' = [ec \in Epochs \X (1..MaxCmd) |->
                                         IF ec = <<e, c>> THEN "ok"
                                         ELSE IF memF > 0 /\ ec = <<e, memF>> THEN "failed"
                                         ELSE srvOutcome[ec]]
             /\ UNCHANGED <<srvDrained, fails, srvHeld>>
          \* the transaction fails; the Failed outcome is recorded durably
          \/ /\ c = last + 1 /\ fails < 1
             /\ fails' = fails + 1
             /\ cmdWire' = cmdWire \ {c}
             /\ ackWire' = ackWire \cup {[c |-> c, o |-> "failed"]}
             /\ srvKnown' = known /\ srvMemFailed' = memF
             /\ IF Bug = "failed-keeps-seq"
                THEN /\ srvLastCmd' = last
                     /\ UNCHANGED <<srvDurableLastCmd, srvOutcome>>
                ELSE /\ srvLastCmd' = c
                     /\ srvDurableLastCmd' = [srvDurableLastCmd EXCEPT ![e] = c]
                     /\ srvOutcome' = [srvOutcome EXCEPT ![<<e, c>>] = "failed"]
             /\ UNCHANGED <<cmdExecCount, srvDrained, srvHeld>>
          \* the transaction fails and so does the record write: consumed in memory only
          \/ /\ c = last + 1 /\ fails < 1
             /\ fails' = fails + 1
             /\ cmdWire' = cmdWire \ {c}
             /\ ackWire' = ackWire \cup {[c |-> c, o |-> "failed"]}
             /\ srvKnown' = known
             /\ srvLastCmd' = IF Bug = "failed-keeps-seq" THEN last ELSE c
             /\ srvMemFailed' = IF Bug = "failed-keeps-seq" THEN memF ELSE c
             /\ UNCHANGED <<cmdExecCount, durVars, srvHeld>>
          \* ahead of last + 1
          \/ /\ c > last + 1
             /\ srvKnown' = known /\ srvLastCmd' = last /\ srvMemFailed' = memF
             /\ IF known = "cmd" /\ Bug # "cmd-before-hello"
                THEN IF Cardinality(srvHeld) < HoldMax
                     THEN /\ cmdWire' = cmdWire \ {c}
                          /\ srvHeld' = srvHeld \cup {c}
                          /\ UNCHANGED ackWire
                     ELSE IF Bug = "drop-when-full"
                     THEN /\ cmdWire' = cmdWire \ {c}
                          /\ UNCHANGED <<ackWire, srvHeld>>
                     ELSE \* the read stops at c: only the entry itself happens
                          /\ entering
                          /\ UNCHANGED <<cmdWire, ackWire, srvHeld>>
                ELSE /\ cmdWire' = cmdWire \ {c}
                     /\ ackWire' = ackWire \cup {[c |-> c, o |-> "outoforder"]}
                     /\ UNCHANGED srvHeld
             /\ UNCHANGED <<cmdExecCount, durVars, fails>>
    /\ UNCHANGED <<winCmdVars, helloWire, storeVars, streamVars, badVars,
                   restarts, takes, clientEpoch, swaps, handover, connClient>>

Erased(e) ==
    /\ srvDurableLastCmd' = [srvDurableLastCmd EXCEPT ![e] = 0]
    /\ srvOutcome' = [ec \in Epochs \X (1..MaxCmd) |-> IF ec[1] = e THEN "none" ELSE srvOutcome[ec]]
    /\ srvDrained' = [srvDrained EXCEPT ![e] = 0]

MayErase(e) == Drained(e) \/ Bug = "erase-undrained"

\* Another epoch of this client_id takes the server session (another window, or a relaunch while
\* this one reconnects). This window's connection is gone, so its wires are lost and it will say
\* hello again; its record is erased by supersede only when drained (write_dedup_unlocked), else
\* trimmed, which changes nothing this model tracks.
SessionTaken ==
    /\ takes < 1
    /\ takes' = takes + 1
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ winNeedsHello' = TRUE /\ winUnsent' = winPendingCmds
    /\ srvKnown' = "none" /\ srvLastCmd' = 0 /\ srvMemFailed' = 0 /\ srvHeld' = {}
    /\ IF MayErase(clientEpoch) THEN Erased(clientEpoch) ELSE UNCHANGED durVars
    /\ deltaWire' = {} /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ UNCHANGED <<winNextCmd, winPendingCmds, cmdExecCount, storeVars, winApplied, winReplica,
                   badVars, fails, restarts, clientEpoch, swaps, handover, connClient>>

\* The LRU cap drops this epoch's record while its session stays live on this server.
EvictRecord ==
    /\ takes < 1
    /\ srvDurableLastCmd[clientEpoch] > 0
    /\ MayErase(clientEpoch)
    /\ takes' = takes + 1
    /\ Erased(clientEpoch)
    /\ UNCHANGED <<winCmdVars, wireCmdVars, srvCmdVars, storeVars, streamVars, badVars,
                   fails, restarts, clientEpoch, swaps, handover, connClient>>

LinkDrop ==
    /\ deltaWire' = {} /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ winNeedsHello' = TRUE /\ winUnsent' = winPendingCmds
    /\ UNCHANGED <<winNextCmd, winPendingCmds, srvCmdVars, durVars, storeVars, winApplied, winReplica,
                   badVars, ctlVars>>

\* A server restart without handover: the session is forgotten, the records stay.
ServerRestart ==
    /\ restarts < 1
    /\ restarts' = restarts + 1
    /\ deltaWire' = {} /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ winNeedsHello' = TRUE /\ winUnsent' = winPendingCmds
    /\ srvKnown' = "none" /\ srvLastCmd' = 0 /\ srvMemFailed' = 0 /\ srvHeld' = {}
    /\ UNCHANGED <<winNextCmd, winPendingCmds, cmdExecCount, durVars, storeVars, winApplied, winReplica,
                   badVars, fails, takes, clientEpoch, swaps, handover, connClient>>

\* A window restart without handover: a new epoch, starting at seq 1; the old one never returns.
WindowRestart ==
    /\ clientEpoch < 2
    /\ clientEpoch' = clientEpoch + 1
    /\ winNextCmd' = 0 /\ winPendingCmds' = {} /\ winNeedsHello' = TRUE /\ winUnsent' = {}
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ srvKnown' = "none" /\ srvLastCmd' = 0 /\ srvMemFailed' = 0 /\ srvHeld' = {}
    /\ UNCHANGED <<cmdExecCount, durVars, storeVars, streamVars, badVars,
                   fails, restarts, takes, swaps, handover, connClient>>

SwapHandover ==
    /\ swaps < MaxSwaps
    /\ swaps' = swaps + 1
    /\ IF Bug = "losthandover" /\ (winApplied > 0 \/ winPendingCmds # {})
       THEN /\ winPendingCmds' = {}
            /\ winReplica' = InitState
            /\ winApplied' = 0
            /\ badHandoverLoss' = TRUE
            /\ winUnsent' = {}
       ELSE UNCHANGED <<winPendingCmds, winReplica, winApplied, badHandoverLoss, winUnsent>>
    /\ UNCHANGED <<storeVars, deltaWire, snapWire, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badVersionAccepted, winNextCmd, winNeedsHello, wireCmdVars, srvCmdVars, durVars,
                   fails, restarts, takes, clientEpoch, handover, connClient>>

IncompatiblePeer ==
    /\ Bug = "versionmismatch"
    /\ badVersionAccepted' = TRUE
    /\ UNCHANGED <<storeVars, streamVars, badOutOfOrder, badStaleCompacted, badUncommitted,
                   badHandoverLoss, cmdVars, ctlVars>>

ForeignHello(client_id, conn) ==
    /\ conn \in {1, 2}
    /\ client_id = 1
    /\ \E live \in {1, 2} : live # conn /\ connClient[live] = client_id
    /\ IF Bug = "accept-foreign-hello"
       THEN connClient' = [connClient EXCEPT ![conn] = client_id]
       ELSE UNCHANGED <<connClient>>
    /\ UNCHANGED <<storeVars, streamVars, badVars, cmdVars,
                   fails, restarts, takes, clientEpoch, swaps, handover>>

Next ==
    \/ StageStoreTx \/ CommitStoreTx \/ WitnessUncommittedSync \/ CompactStore
    \/ WindowApplyDelta \/ ServerResumeCatchUp \/ WindowApplySnapshot
    \/ WindowSendHello \/ WindowSendCmd \/ WindowFlush \/ WindowRecvAck
    \/ ServerRecvHello \/ ServerExecCmd
    \/ SessionTaken \/ EvictRecord \/ LinkDrop \/ ServerRestart \/ WindowRestart
    \/ SwapHandover \/ IncompatiblePeer
    \/ (\E client_id \in {1}, conn \in {2} : ForeignHello(client_id, conn))

Spec == Init /\ [][Next]_vars

OrderedSeq == ~badOutOfOrder
NoStaleCompactedResume == ~badStaleCompacted
CmdAtMostOnce == \A e \in Epochs, c \in 1..MaxCmd : cmdExecCount[<<e, c>>] <= 1
\* Every ack carries the command's real outcome: never an answer for a seq the server neither ran
\* nor failed (the code's AckEvicted for a command never run), and never OutOfOrder, after which
\* the window drops the command and every later seq is refused too.
AckHasOutcome == \A a \in ackWire : a.o \in {"ok", "failed"}
\* Once the hello is in, no pending command is stranded above a gap no retry can fill.
NoCmdWedge ==
    srvKnown = "hello" =>
        \A c \in winPendingCmds : (c <= srvLastCmd + 1) \/ (\E p \in winPendingCmds : p < c)
\* No command the window sent and still waits on is lost: it is on sync.cmd, held by the server,
\* or answered on the way back. (One dropped unanswered strands the window: it never resends a
\* command it has sent on this link, and every later seq is then out of order.)
NoCmdLost ==
    \A c \in winPendingCmds \ winUnsent :
        c \in cmdWire \/ c \in srvHeld \/ \E a \in ackWire : a.c = c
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
