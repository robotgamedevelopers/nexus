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
     must still read what the server sent while its own command send is refused. A snapshot whose
     bytes pass the outbox cap is admitted from a held cursor (snapOpen, pinned at snapSeq)
     one unit at a time, leaving a reserve under the cap, and applied once (snapWire). The hold is
     the pin, not a copy of every byte. A swap keeps it. A link that is never read is dropped.
     Bug "early-stream" moves the window to the head while the hold is open.
   - Liveness under fairness (FairSpec): with finitely many link drops, every command the window
     sends is answered and both windows' replicas converge on the store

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
          \* | "drop-when-full" | "hello-seen-before-reply" | "tick-skips-read" | "gapped-dedup"
          \* | "no-state-gate" | "unbounded-outbox" | "early-stream" | "never-reads" | "stall-ignored"
    , OldWindow  \* TRUE: model the wire-1 window and dedup-only transactions
    , QueueFull  \* TRUE: model the queues toward the window filling up

VARIABLES
    \* store and stream
    srvSeq, srvFloor, srvStore, srvLog, stagedPending, compacts,
    winApplied, winReplica,
    deltaWire,       \* set of [prev: 0..MaxTx, seq: 1..MaxTx, k: Keys, v: 0..MaxTx]
    snapWire,        \* [present: BOOLEAN, seq: 0..MaxTx, state: [Keys -> 0..MaxTx]]
    snapOpen,        \* a lazy snapshot cursor is open (the held snapshot)
    snapSeq,         \* store seq the cursor is pinned to
    snapLeft,        \* units still to admit before snapWire is published
    snapPin,         \* store value at snapSeq; later commits do not move it
    badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
    badEarlyStream,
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
    fails, restarts, takes, clientEpoch, swaps, handover, connClient,
    \* the wire-1 window (OldWindow)
    oldApplied, oldReplica,
    oldWire,         \* set of [prev, seq, k, v] batches to it; k = NoKey is an empty batch
    \* the queues toward the window (QueueFull)
    outQ,            \* replies waiting in the server's outbox (the link refused them); 0 = none
    fills,
    drops            \* 1 once a never-reading link has been dropped by the stall

storeVars == <<srvSeq, srvFloor, srvStore, srvLog, stagedPending, compacts>>
streamVars == <<winApplied, winReplica, deltaWire, snapWire, snapOpen, snapSeq, snapLeft, snapPin>>
badVars == <<badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted, badEarlyStream>>
winCmdVars == <<winNextCmd, winPendingCmds, winNeedsHello, winUnsent>>
wireCmdVars == <<cmdWire, ackWire, helloWire>>
srvCmdVars == <<srvKnown, srvLastCmd, srvMemFailed, srvHeld, cmdExecCount>>
durVars == <<srvDurableLastCmd, srvOutcome, srvDrained>>
ctlVars == <<fails, restarts, takes, clientEpoch, swaps, handover, connClient>>
cmdVars == <<winCmdVars, wireCmdVars, srvCmdVars, durVars>>
oldVars == <<oldApplied, oldReplica, oldWire>>
qVars == <<outQ, fills, drops>>

\* Something waits in the server's outbox: what it sends next waits too, and it reads no commands.
srvOutFull == outQ > 0

vars == <<storeVars, streamVars, badVars, cmdVars, ctlVars, oldVars, qVars>>

InitState == [k \in Keys |-> 0]
Epochs == 1..2
Outcomes == {"none", "ok", "failed", "outoforder"}
Min(S) == CHOOSE m \in S : \A p \in S : m <= p
Max(S) == CHOOSE m \in S : \A p \in S : m >= p
Dedup == "dedup"  \* srvLog's key for a dedup-only transaction: it touches nothing a window sees
NoKey == "none"   \* an empty batch's key
IsVis(n) == srvLog[n].k # Dedup
\* The next transaction after a that a window sees, or 0; the last one at or before n, or 0.
NextVis(a) == LET S == {n \in (a + 1)..srvSeq : IsVis(n)} IN IF S = {} THEN 0 ELSE Min(S)
LastVis(n) == LET S == {m \in 1..n : IsVis(m)} IN IF S = {} THEN 0 ELSE Max(S)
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
    /\ oldApplied \in 0..MaxTx /\ oldApplied <= srvSeq
    /\ outQ \in Nat /\ fills \in 0..1 /\ drops \in 0..1
    /\ snapOpen \in BOOLEAN /\ snapSeq \in 0..MaxTx /\ snapLeft \in 0..2
    /\ snapPin \in [Keys -> 0..MaxTx]
    /\ ~badOutOfOrder /\ ~badStaleCompacted /\ ~badUncommitted /\ ~badHandoverLoss /\ ~badVersionAccepted
    /\ ~badEarlyStream

Init ==
    /\ srvSeq = 0 /\ srvFloor = 1 /\ srvStore = InitState /\ srvLog = <<>>
    /\ stagedPending = FALSE /\ compacts = 0
    /\ winApplied = 0 /\ winReplica = InitState
    /\ deltaWire = {} /\ snapWire = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ snapOpen = FALSE /\ snapSeq = 0 /\ snapLeft = 0 /\ snapPin = InitState
    /\ badOutOfOrder = FALSE /\ badStaleCompacted = FALSE /\ badUncommitted = FALSE
    /\ badHandoverLoss = FALSE /\ badVersionAccepted = FALSE /\ badEarlyStream = FALSE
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
    /\ oldApplied = 0 /\ oldReplica = InitState /\ oldWire = {}
    /\ outQ = 0 /\ fills = 0 /\ drops = 0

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
            entry == [prev |-> LastVis(srvSeq), seq |-> ns, k |-> k, v |-> ns]
        IN /\ srvSeq' = ns
           /\ srvStore' = [srvStore EXCEPT ![k] = ns]
           /\ srvLog' = Append(srvLog, [k |-> k, v |-> ns])
           /\ stagedPending' = FALSE
           /\ deltaWire' = IF Cardinality(deltaWire) < 3 THEN deltaWire \cup {entry} ELSE deltaWire
    /\ UNCHANGED <<srvFloor, compacts, winApplied, winReplica, snapWire, badVars, cmdVars, ctlVars>>

\* A dedup-only transaction: a command's drained mark or Failed record (never streamed to a wire-2
\* window). Here an environment step; in the code each wire-2 window's commands leave them.
CommitDedupTx ==
    /\ OldWindow /\ ~stagedPending /\ srvSeq < MaxTx
    /\ srvSeq' = srvSeq + 1
    /\ srvLog' = Append(srvLog, [k |-> Dedup, v |-> srvSeq + 1])
    /\ UNCHANGED <<srvFloor, srvStore, stagedPending, compacts, streamVars, badVars, cmdVars, ctlVars>>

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
                   badVersionAccepted, cmdVars, ctlVars>>

ServerResumeCatchUp ==
    /\ winApplied < srvSeq
    /\ \/ /\ snapOpen /\ Bug # "no-state-gate"
          /\ UNCHANGED <<deltaWire, snapWire, snapOpen, snapSeq, snapLeft, snapPin, badStaleCompacted>>
       \/ /\ ~snapOpen
          /\ IF winApplied + 1 >= srvFloor
             THEN LET ns == NextVis(winApplied)  \* a wire-2 window is never sent a dedup-only transaction
                      ent == srvLog[ns]
                  IN /\ ns # 0
                     /\ deltaWire' = IF Cardinality(deltaWire) < 3
                                     THEN deltaWire \cup {[prev |-> winApplied, seq |-> ns, k |-> ent.k, v |-> ent.v]}
                                     ELSE deltaWire
                     /\ UNCHANGED <<snapWire, snapOpen, snapSeq, snapLeft, snapPin, badStaleCompacted>>
             ELSE IF Bug = "stalecompacted"
                  THEN /\ badStaleCompacted' = TRUE
                       /\ UNCHANGED <<deltaWire, snapWire, snapOpen, snapSeq, snapLeft, snapPin>>
                  ELSE /\ snapOpen' = TRUE /\ snapSeq' = srvSeq /\ snapLeft' = 1 /\ snapPin' = srvStore
                       /\ UNCHANGED <<deltaWire, snapWire, badStaleCompacted>>
    /\ UNCHANGED <<storeVars, winApplied, winReplica, badOutOfOrder, badUncommitted, badHandoverLoss,
                   badVersionAccepted, badEarlyStream, cmdVars, ctlVars>>

WindowApplySnapshot ==
    /\ snapWire.present
    /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ IF snapWire.seq >= winApplied
       THEN /\ winApplied' = snapWire.seq
            /\ winReplica' = snapWire.state
       ELSE UNCHANGED <<winApplied, winReplica>>
    /\ UNCHANGED <<storeVars, deltaWire, snapOpen, snapSeq, snapLeft, snapPin, badVars, cmdVars, ctlVars>>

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
\* commands are then judged, lowest first: they go back ahead of the rest of sync.cmd. Its
\* replies (ServerHello, the stream, the held commands' acks) wait in the server's outbox when the
\* queue is full; bug "hello-seen-before-reply" (the code before the outbox) marks the hello seen,
\* then fails on the full queue and never replays the held commands.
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
    /\ IF Bug = "hello-seen-before-reply" /\ srvOutFull
       THEN UNCHANGED <<cmdWire, srvHeld>>
       ELSE /\ cmdWire' = cmdWire \cup srvHeld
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
    /\ snapOpen' = FALSE /\ snapLeft' = 0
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
    /\ snapOpen' = FALSE /\ snapLeft' = 0
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ winNeedsHello' = TRUE /\ winUnsent' = winPendingCmds
    /\ UNCHANGED <<winNextCmd, winPendingCmds, srvCmdVars, durVars, storeVars, winApplied, winReplica,
                   badVars, ctlVars>>

\* A server restart without handover: the session is forgotten, the records stay.
ServerRestart ==
    /\ restarts < 1
    /\ restarts' = restarts + 1
    /\ deltaWire' = {} /\ snapWire' = [present |-> FALSE, seq |-> 0, state |-> InitState]
    /\ snapOpen' = FALSE /\ snapLeft' = 0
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
    /\ UNCHANGED <<storeVars, streamVars, badVars, cmdVars, ctlVars, qVars>>

\* The base WindowSync::handle_delta_batch: only prev = applied and tx = applied + 1 is applied.
OldApplyDelta ==
    /\ \E d \in oldWire:
        /\ oldWire' = oldWire \ {d}
        /\ IF d.prev = oldApplied /\ d.seq = oldApplied + 1
           THEN /\ oldApplied' = d.seq
                /\ oldReplica' = IF d.k = NoKey THEN oldReplica ELSE [oldReplica EXCEPT ![d.k] = d.v]
           ELSE UNCHANGED <<oldApplied, oldReplica>>
    /\ UNCHANGED <<storeVars, streamVars, badVars, cmdVars, ctlVars, qVars>>

----------------------------------------------------------------------------
\* The queues toward the window (QueueFull).

\* ServerOptions::max_outbox_bytes, in replies. A snapshot past that cap is streamed: frames
\* wait outside the outbox and are admitted as it drains (v1 src/sync/pacer.cpp streams a state
\* past one frame, codec::kMaxDiffBytes, the same way) and that size does not drop the link.
\* This model counts replies, not bytes.
OutCap == 2

\* The server reads no commands: it is stopped at one it cannot hold before the hello, or its
\* queues toward the window are full (acks would have nowhere to go).
Stalled ==
    /\ cmdWire # {} /\ srvKnown # "hello" /\ Cardinality(srvHeld) >= HoldMax
    /\ Min(cmdWire) > (IF srvKnown = "none" THEN srvDurableLastCmd[clientEpoch] ELSE srvLastCmd) + 1
CmdSendBlocked == cmdWire # {} /\ (srvOutFull \/ Stalled)

FillOut ==
    /\ QueueFull /\ fills < 1 /\ ~srvOutFull
    /\ outQ' = 1 /\ fills' = fills + 1 /\ UNCHANGED drops
    /\ UNCHANGED <<storeVars, streamVars, badVars, cmdVars, ctlVars, oldVars>>

\* WindowSync::tick reads what the server sent. Bug "tick-skips-read" (the tick before): not while
\* its own command send is refused, which, with the server reading no commands, is for good.
WindowDrain ==
    /\ srvOutFull
    /\ Bug = "tick-skips-read" => ~CmdSendBlocked
    /\ Bug \notin {"never-reads", "stall-ignored"}
    /\ outQ' = outQ - 1 /\ UNCHANGED drops
    /\ UNCHANGED <<storeVars, streamVars, badVars, cmdVars, ctlVars, oldVars, fills>>

----------------------------------------------------------------------------
\* The actions with the new variables: a new link (drop, restart, take, window restart) starts
\* with empty queues; the server reads no commands while its queues toward the window are full.
Keep == UNCHANGED <<oldVars, qVars>>
NewLink == outQ' = 0 /\ UNCHANGED <<oldVars, fills, drops>>
SExec == ServerExecCmd /\ ~srvOutFull /\ Keep
\* A peer on the link may ask again for a snapshot at any time (a resync request, or a hello that
\* claims nothing new, which costs the server as much): a window after a refused reply, or a buggy
\* or hostile one. It repeats the claim the server holds, so only the outbox sees it.
PeerHello ==
    /\ QueueFull /\ helloWire = -1 /\ ~winNeedsHello /\ srvKnown = "hello"
    /\ helloWire' = srvDrained[clientEpoch]
    /\ UNCHANGED <<winCmdVars, cmdWire, ackWire, srvCmdVars, durVars, storeVars, streamVars, badVars,
                   ctlVars, oldVars, qVars>>
\* ServerSync reads sync.state (hellos, resync requests) only while none of its frames wait in the
\* outbox and no snapshot is still being admitted, as it reads sync.cmd only while no acks wait;
\* so a peer's hellos cannot pile snapshot on snapshot. A snapshot past the cap is streamed,
\* not dropped. A further reply past the cap drops the link. Bugs: "no-state-gate" reads sync.state
\* anyway (the cap still bounds the outbox); "unbounded-outbox" has neither gate nor cap; and
\* "hello-seen-before-reply", the code before the outbox, had no gate either.
SHello ==
    \/ outQ = 0 /\ ~snapOpen /\ ServerRecvHello /\ Keep
    \/ /\ (outQ > 0 \/ snapOpen) /\ Bug \in {"no-state-gate", "unbounded-outbox", "hello-seen-before-reply"}
       /\ IF outQ + 1 > OutCap /\ Bug # "unbounded-outbox"
          THEN LinkDrop /\ NewLink
          ELSE ServerRecvHello /\ outQ' = outQ + 1 /\ UNCHANGED <<oldVars, fills, drops>>
WFlush == WindowFlush /\ Keep
WAck == WindowRecvAck /\ Keep
WHello == WindowSendHello /\ Keep
SCatch == ServerResumeCatchUp /\ Keep
WDelta == WindowApplyDelta /\ Keep
WSnap == WindowApplySnapshot /\ Keep
Drop == Bug \notin {"never-reads", "stall-ignored"} /\ LinkDrop /\ NewLink

\* One admit step of the held cursor. The last unit publishes snapWire from the pin, not srvStore.
\* QueueFull leaves one outbox slot free (the reserve). A swap does not clear snapOpen.
AdmitSnap ==
    /\ snapOpen
    /\ \/ /\ snapLeft > 0
          /\ (QueueFull => outQ + 1 < OutCap)
          /\ snapLeft' = snapLeft - 1
          /\ outQ' = IF QueueFull THEN outQ + 1 ELSE outQ
          /\ UNCHANGED <<snapOpen, snapSeq, snapPin, snapWire, fills, drops>>
       \/ /\ snapLeft = 0
          /\ snapOpen' = FALSE
          /\ snapWire' = [present |-> TRUE, seq |-> snapSeq, state |-> snapPin]
          /\ UNCHANGED <<snapSeq, snapLeft, snapPin, outQ, fills, drops>>
    /\ UNCHANGED <<storeVars, winApplied, winReplica, deltaWire, badVars, cmdVars, ctlVars, oldVars>>

\* The stream position moves to the head while the hold is still open, so the pin is skipped.
EarlyStream ==
    /\ Bug = "early-stream" /\ snapOpen
    /\ winApplied' = srvSeq /\ winReplica' = srvStore
    /\ snapOpen' = FALSE /\ badEarlyStream' = TRUE
    /\ UNCHANGED <<storeVars, deltaWire, snapWire, snapSeq, snapLeft, snapPin,
                   badOutOfOrder, badStaleCompacted, badUncommitted, badHandoverLoss, badVersionAccepted,
                   cmdVars, ctlVars, oldVars, qVars>>

\* No byte accepted while a snapshot is open or the outbox still holds frames: drop the link by name.
StallDrop ==
    /\ Bug # "stall-ignored" /\ drops < 1
    /\ (outQ > 0 \/ snapOpen)
    /\ LinkDrop
    /\ outQ' = 0 /\ drops' = drops + 1 /\ UNCHANGED fills
    /\ UNCHANGED <<oldVars>>

Next ==
    \/ ((StageStoreTx \/ CommitStoreTx \/ WitnessUncommittedSync \/ CompactStore) /\ Keep)
    \/ (CommitDedupTx /\ Keep)
    \/ WDelta \/ SCatch \/ WSnap
    \/ WHello \/ (WindowSendCmd /\ Keep) \/ WFlush \/ WAck \/ PeerHello
    \/ SHello \/ SExec
    \/ ((SessionTaken \/ ServerRestart \/ WindowRestart) /\ NewLink) \/ Drop
    \/ ((EvictRecord \/ SwapHandover \/ IncompatiblePeer) /\ Keep)
    \/ ((\E client_id \in {1}, conn \in {2} : ForeignHello(client_id, conn)) /\ Keep)
    \/ OldCatchUp \/ OldApplyDelta
    \/ FillOut \/ WindowDrain
    \/ AdmitSnap \/ EarlyStream \/ StallDrop

Spec == Init /\ [][Next]_vars

\* Fairness: the server and the window keep taking the steps the code takes on every tick.
FairSpec ==
    /\ Spec
    /\ WF_vars(SExec) /\ WF_vars(SHello) /\ WF_vars(WHello) /\ WF_vars(WFlush) /\ WF_vars(WAck)
    /\ WF_vars(WindowDrain) /\ WF_vars(SCatch) /\ WF_vars(WDelta) /\ WF_vars(WSnap)
    /\ WF_vars(OldCatchUp) /\ WF_vars(OldApplyDelta)
    /\ WF_vars(AdmitSnap) /\ WF_vars(StallDrop)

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
\* The server's outbox stays within its cap.
OutboxBounded == outQ <= OutCap
HandoverIntegrity == ~badHandoverLoss
OnlyCommittedSynced == ~badUncommitted
VersionGate == ~badVersionAccepted
NoForeignHello ==
    \A c1, c2 \in {1, 2} :
        (connClient[c1] # 0 /\ connClient[c1] = connClient[c2]) => c1 = c2
ReplicaExact ==
    /\ winApplied <= srvSeq
    /\ (winApplied = srvSeq => winReplica = srvStore)
    /\ (NextVis(winApplied) = 0 => winReplica = srvStore)  \* only dedup-only transactions after it
OldReplicaExact == oldApplied = srvSeq => oldReplica = srvStore

\* Liveness, given finitely many link drops (each one loses the wires, and the window starts over).
FinitelyManyDrops == <>[][~Drop]_vars
\* Every command the window sends is answered (no command lost or wedged for good).
CmdsAnswered == FinitelyManyDrops => \A c \in 1..MaxCmd : (c \in winPendingCmds) ~> (c \notin winPendingCmds)
\* Both windows' replicas converge on the store.
WindowsConverge == FinitelyManyDrops => (<>[](winReplica = srvStore) /\ (OldWindow => <>[](oldReplica = srvStore)))
NoEarlyStream == ~badEarlyStream
\* A window that never reads (WindowDrain disabled) is dropped. Not a state invariant of Bug = "none".
NeverReaderDropped == <>[](outQ = 0 /\ ~snapOpen)
=============================================================================
