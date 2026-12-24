--------------------------- MODULE AppSyncCmdHalf ---------------------------
(* The command half of AppSync (AppSync.tla composes it with AppSyncStoreHalf): the window's
   commands, sync.cmd and sync.state, the server session for this client_id and its durable
   records, the faults, the server's outbox toward the window. It declares only these variables, so
   no action here can read or write the store half: SANY refuses one that tries. The steps a new
   link takes here (LinkDropCmd, ServerRestartCmd, SessionTakenCmd, and SExecDropCmd, where the
   server drops the link at the ack bound) also clear the store half's stream: AppSync.tla adds
   that. *)
EXTENDS AppSyncBase

CONSTANTS
    MaxCmd,
    QueueFull  \* TRUE: model the queues toward the window filling up

VARIABLES
    \* window command state
    winNextCmd, winPendingCmds,
    winNeedsHello,   \* a hello is due; nothing is sent on sync.cmd before it
    winUnsent,       \* pending seqs not yet sent on this link (all of them after a reconnect)
    winProbe,        \* a new link with commands pending: only the lowest is sent until an ack comes
    \* wires
    cmdWire,         \* set of seqs on sync.cmd
    ackWire,         \* set of [c, o]: the CommandAck for seq c with outcome o
    helloWire,       \* -1, or the watermark of the hello on sync.state
    \* server session for this client_id (in memory)
    srvKnown,        \* "none" | "cmd" (entered by a command, no hello yet) | "hello"
    srvLastCmd,
    srvMemFailed,    \* a seq consumed as Failed in memory only (its record write failed), or 0
    srvHeld,         \* seqs read off sync.cmd and held before the hello (ServerSync's parked)
    srvMemDrained,   \* the session's reported watermark in memory (ClientSession::drained)
    cmdExecCount,
    \* durable, per epoch
    srvDurableLastCmd, srvOutcome, srvDrained,
    \* faults and connections
    fails, restarts, takes, clientEpoch, connClient,
    \* the queues toward the window (QueueFull)
    outQ,            \* replies waiting in the server's outbox (the link refused them); 0 = none
    fills,
    dropBy           \* who dropped the link last: "none", "env" (Drop, a restart, a take) or "server" (the ack bound)

winCmdVars == <<winNextCmd, winPendingCmds, winNeedsHello, winUnsent, winProbe>>
wireCmdVars == <<cmdWire, ackWire, helloWire>>
srvCmdVars == <<srvKnown, srvLastCmd, srvMemFailed, srvHeld, srvMemDrained, cmdExecCount>>
durVars == <<srvDurableLastCmd, srvOutcome, srvDrained>>
cmdVars == <<winCmdVars, wireCmdVars, srvCmdVars, durVars>>
cCtl == <<fails, restarts, takes, clientEpoch, connClient>>
qVars == <<outQ, fills, dropBy>>
cVars == <<cmdVars, cCtl, qVars>>

\* Something waits in the server's outbox: what it sends next waits too, and it reads no commands.
srvOutFull == outQ > 0

Epochs == 1..2
Outcomes == {"none", "ok", "failed", "outoforder"}
\* ServerOptions::max_parked_bytes_per_client, at its least that still holds (one command is always held).
HoldMax == 1
\* ServerOptions::max_unreported_ack_bytes, in acks: the most executed commands whose acks the server
\* keeps above the window's reported watermark before it executes another. It never stops reading
\* sync.cmd: the command whose ack crosses the bound runs, and in that same step its ack is not
\* sent and the link drops (AnswerOrDrop); a new command that finds the session already past the
\* bound is not run (handle_command's ack_bound_passed check, before the run). After this link's
\* hello (the watermark has not moved) the link drops again; before it, the command is held as an
\* early command is (srvHeld), since the hello on its way may lower the count: sync.state and
\* sync.cmd are not ordered. Bugs: "unbounded-acks" has no bound; "run-when-over" has only the
\* check after the run, so each new link runs one command more; "drop-before-hello" drops at once
\* before the hello too, so a resent command that overtakes its hello is dropped on every link.
AckMax == 1
AckRoom(last, memD) == Bug \in {"unbounded-acks", "run-when-over"} \/ last - memD <= AckMax
\* What a step of ServerExecCmd(drop) does to this half's side of the link: it keeps it (drop is
\* FALSE), or the server drops it itself at the ack bound (drop is TRUE): as LinkDropCmd, and
\* AppSync.tla clears the stream in the same step.
WireKeep(drop) == ~drop /\ UNCHANGED <<winNeedsHello, winUnsent, winProbe, helloWire, dropBy>>
WireDrop(drop) ==
    /\ drop
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ winNeedsHello' = TRUE /\ winUnsent' = winPendingCmds /\ winProbe' = (winPendingCmds # {})
    /\ srvKnown' = "cmd" /\ srvHeld' = {}
    /\ dropBy' = "server"
\* A new command ran, leaving newLast the session's last seq: its ack is sent, or, past the bound,
\* the link drops in the same step (the outcome is in the record; the resend is answered from it).
AnswerOrDrop(drop, c, o, newLast, memD, known) ==
    IF Bug # "unbounded-acks" /\ newLast - memD > AckMax
    THEN WireDrop(drop)
    ELSE /\ cmdWire' = cmdWire \ {c}
         /\ ackWire' = ackWire \cup {[c |-> c, o |-> o]}
         /\ WireKeep(drop)
         /\ srvKnown' = known /\ UNCHANGED srvHeld

\* The window's acked watermark: every seq at or below it has had its outcome delivered.
Watermark == IF winPendingCmds = {} THEN winNextCmd ELSE Min(winPendingCmds) - 1
Outcome(c) == srvOutcome[<<clientEpoch, c>>]
Drained(e) == srvDrained[e] >= srvDurableLastCmd[e]

CmdTypeOK ==
    /\ winNextCmd \in 0..MaxCmd
    /\ winPendingCmds \subseteq 1..MaxCmd
    /\ winNeedsHello \in BOOLEAN
    /\ winUnsent \subseteq winPendingCmds
    /\ winProbe \in BOOLEAN
    /\ cmdWire \subseteq 1..MaxCmd
    /\ ackWire \subseteq [c: 1..MaxCmd, o: Outcomes]
    /\ helloWire \in -1..MaxCmd
    /\ srvKnown \in {"none", "cmd", "hello"}
    /\ srvLastCmd \in 0..MaxCmd
    /\ srvMemFailed \in 0..MaxCmd
    /\ srvHeld \subseteq 1..MaxCmd
    /\ srvMemDrained \in 0..MaxCmd
    /\ srvDurableLastCmd \in [Epochs -> 0..MaxCmd]
    /\ srvOutcome \in [Epochs \X (1..MaxCmd) -> Outcomes]
    /\ srvDrained \in [Epochs -> 0..MaxCmd]
    /\ fails \in 0..1 /\ restarts \in 0..1 /\ takes \in 0..1
    /\ clientEpoch \in Epochs
    /\ connClient \in [{1, 2} -> {0, 1}]
    /\ outQ \in Nat /\ fills \in 0..1
    /\ dropBy \in {"none", "env", "server"}

CmdInit ==
    /\ winNextCmd = 0 /\ winPendingCmds = {} /\ winNeedsHello = TRUE /\ winUnsent = {} /\ winProbe = FALSE
    /\ cmdWire = {} /\ ackWire = {} /\ helloWire = -1
    /\ srvKnown = "none" /\ srvLastCmd = 0 /\ srvMemFailed = 0 /\ srvHeld = {} /\ srvMemDrained = 0
    /\ cmdExecCount = [ec \in Epochs \X (1..MaxCmd) |-> 0]
    /\ srvDurableLastCmd = [e \in Epochs |-> 0]
    /\ srvOutcome = [ec \in Epochs \X (1..MaxCmd) |-> "none"]
    /\ srvDrained = [e \in Epochs |-> 0]
    /\ fails = 0 /\ restarts = 0 /\ takes = 0 /\ clientEpoch = 1
    /\ connClient = [cn \in {1, 2} |-> IF cn = 1 THEN 1 ELSE 0]
    /\ outQ = 0 /\ fills = 0 /\ dropBy = "none"

----------------------------------------------------------------------------
\* Commands

\* WindowSync::send_hello_unlocked: the hello carries the acked watermark (bug: the old tick()
\* hello, whose figure counted pending commands as acked).
WindowSendHello ==
    /\ winNeedsHello
    /\ winNeedsHello' = FALSE
    /\ helloWire' = IF Bug = "hello-claims-pending" THEN winNextCmd ELSE Watermark
    /\ UNCHANGED <<winNextCmd, winPendingCmds, winUnsent, winProbe, cmdWire, ackWire, srvCmdVars, durVars, cCtl>>

\* send_command queues the seq; flush_pending_commands sends every unsent pending seq, in order
\* (the server takes the lowest first), and sends nothing while a hello is due, nor while the
\* lowest pending seq, sent alone on a new link (winProbe), waits for its ack.
WindowSendCmd ==
    /\ winNextCmd < MaxCmd
    /\ LET c == winNextCmd + 1
       IN /\ winNextCmd' = c
          /\ winPendingCmds' = winPendingCmds \cup {c}
          /\ IF winNeedsHello \/ winProbe
             THEN /\ winUnsent' = winUnsent \cup {c}
                  /\ UNCHANGED cmdWire
             ELSE /\ cmdWire' = cmdWire \cup winUnsent \cup {c}
                  /\ winUnsent' = {}
    /\ UNCHANGED <<winNeedsHello, winProbe, ackWire, helloWire, srvCmdVars, durVars, cCtl>>

\* tick(): after the hello, the pending seqs a reconnect marked unsent go out, in order: the lowest
\* alone, and the rest once an ack has come. The hello reports every seq below the lowest, so the
\* server answers the lowest whatever its ack bound says, and each link moves the watermark. Bug
\* "resend-all": all go at once, and the server's drop at the bound (a new seq behind the resent
\* ones) loses their answers with the link, on every link. "run-when-over" has that window too: the
\* server's check before a run is what bounds the acks kept for a window that does not follow this rule
\* (AppSyncResendAll.cfg: with the check, the bound holds for it).
WindowFlush ==
    /\ ~winNeedsHello /\ winUnsent # {}
    /\ LET now == IF winProbe /\ Bug \notin {"resend-all", "run-when-over"} THEN winUnsent \cap {Min(winPendingCmds)} ELSE winUnsent
       IN /\ now # {}
          /\ cmdWire' = cmdWire \cup now
          /\ winUnsent' = winUnsent \ now
    /\ UNCHANGED <<winNextCmd, winPendingCmds, winNeedsHello, winProbe, ackWire, helloWire, srvCmdVars, durVars, cCtl>>

\* The window drops a pending command on any ack, whatever its outcome (handle_command_ack).
\* sync.cmd is one ordered stream and the server answers in seq order, so acks arrive lowest
\* first and a link drop loses only a suffix: the pending seqs are always the top of the range.
WindowRecvAck ==
    /\ \E a \in ackWire:
        /\ \A b \in ackWire : a.c <= b.c
        /\ ackWire' = ackWire \ {a}
        /\ winPendingCmds' = winPendingCmds \ {a.c}
        /\ winUnsent' = winUnsent \ {a.c}
    /\ winProbe' = FALSE
    /\ UNCHANGED <<winNextCmd, winNeedsHello, cmdWire, helloWire, srvCmdVars, durVars, cCtl>>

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
          /\ srvMemDrained' = Max2(IF srvKnown = "none" THEN srvDrained[e] ELSE srvMemDrained, wm)
    /\ helloWire' = -1
    /\ srvKnown' = "hello"
    /\ srvMemFailed' = IF srvKnown = "none" THEN 0 ELSE srvMemFailed
    /\ IF Bug = "hello-seen-before-reply" /\ srvOutFull
       THEN UNCHANGED <<cmdWire, srvHeld>>
       ELSE /\ cmdWire' = cmdWire \cup srvHeld
            /\ srvHeld' = {}
    /\ UNCHANGED <<winCmdVars, ackWire, cmdExecCount, srvDurableLastCmd, srvOutcome, cCtl>>

\* ServerSync::handle_command on the lowest seq on sync.cmd. A session new to this server is
\* entered from the durable record ("cmd"). A command ahead of last + 1 before any hello is held
\* (srvHeld) until the hello's watermark is in; with HoldMax held, the server stops reading
\* sync.cmd (the command stays on the wire, and so does all behind it). After a hello it is
\* answered OutOfOrder, which the window takes as final. Bugs: "cmd-before-hello" answers it
\* OutOfOrder at once; "drop-when-full" drops it unanswered past the bound.
ServerExecCmd(drop) ==
    /\ cmdWire # {}
    /\ LET c == Min(cmdWire)
           e == clientEpoch
           entering == srvKnown = "none"
           known == IF entering THEN "cmd" ELSE srvKnown
           last == IF entering THEN srvDurableLastCmd[e] ELSE srvLastCmd
           memF == IF entering THEN 0 ELSE srvMemFailed
           memD == IF entering THEN srvDrained[e] ELSE srvMemDrained
           Exec == [cmdExecCount EXCEPT ![<<e, c>>] = IF @ < 2 THEN @ + 1 ELSE 2]
       IN \/ /\ c <= last
             /\ cmdWire' = cmdWire \ {c}
             /\ ackWire' = ackWire \cup {[c |-> c, o |-> IF c = memF THEN "failed" ELSE Outcome(c)]}
             /\ WireKeep(drop)
             /\ cmdExecCount' = IF Bug = "duplicatecmd" THEN Exec ELSE cmdExecCount
             /\ srvKnown' = known /\ srvLastCmd' = last /\ srvMemFailed' = memF
             /\ UNCHANGED <<durVars, fails, srvHeld>>
          \* already past the ack bound: not run. After this link's hello the link drops; before
          \* it the command is held as an early one, to be judged once the hello is in.
          \/ /\ c = last + 1
             /\ ~AckRoom(last, memD)
             /\ srvLastCmd' = last /\ srvMemFailed' = memF
             /\ IF known = "hello" \/ Bug = "drop-before-hello"
                THEN WireDrop(drop)
                ELSE /\ WireKeep(drop) /\ srvKnown' = known
                     /\ IF Cardinality(srvHeld) < HoldMax
                        THEN /\ cmdWire' = cmdWire \ {c}
                             /\ srvHeld' = srvHeld \cup {c}
                             /\ UNCHANGED ackWire
                        ELSE \* the read stops at c: only the entry itself happens
                             /\ entering
                             /\ UNCHANGED <<cmdWire, ackWire, srvHeld>>
             /\ UNCHANGED <<cmdExecCount, durVars, fails>>
          \* commits
          \/ /\ c = last + 1
             /\ AckRoom(last, memD)
             /\ AnswerOrDrop(drop, c, "ok", c, memD, known)
             /\ cmdExecCount' = Exec
             /\ srvLastCmd' = c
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
             /\ UNCHANGED <<srvDrained, fails>>
          \* the transaction fails; the Failed outcome is recorded durably
          \/ /\ c = last + 1 /\ fails < 1
             /\ AckRoom(last, memD)
             /\ fails' = fails + 1
             /\ AnswerOrDrop(drop, c, "failed", IF Bug = "failed-keeps-seq" THEN last ELSE c, memD, known)
             /\ srvMemFailed' = memF
             /\ IF Bug = "failed-keeps-seq"
                THEN /\ srvLastCmd' = last
                     /\ UNCHANGED <<srvDurableLastCmd, srvOutcome>>
                ELSE /\ srvLastCmd' = c
                     /\ srvDurableLastCmd' = [srvDurableLastCmd EXCEPT ![e] = c]
                     /\ srvOutcome' = [srvOutcome EXCEPT ![<<e, c>>] = "failed"]
             /\ UNCHANGED <<cmdExecCount, srvDrained>>
          \* the transaction fails and so does the record write: consumed in memory only
          \/ /\ c = last + 1 /\ fails < 1
             /\ AckRoom(last, memD)
             /\ fails' = fails + 1
             /\ AnswerOrDrop(drop, c, "failed", IF Bug = "failed-keeps-seq" THEN last ELSE c, memD, known)
             /\ srvLastCmd' = IF Bug = "failed-keeps-seq" THEN last ELSE c
             /\ srvMemFailed' = IF Bug = "failed-keeps-seq" THEN memF ELSE c
             /\ UNCHANGED <<cmdExecCount, durVars>>
          \* ahead of last + 1
          \/ /\ c > last + 1
             /\ WireKeep(drop)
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
    /\ srvMemDrained' = IF srvKnown = "none" THEN srvDrained[clientEpoch] ELSE srvMemDrained
    /\ UNCHANGED <<winNextCmd, winPendingCmds, restarts, takes, clientEpoch, connClient>>

Erased(e) ==
    /\ srvDurableLastCmd' = [srvDurableLastCmd EXCEPT ![e] = 0]
    /\ srvOutcome' = [ec \in Epochs \X (1..MaxCmd) |-> IF ec[1] = e THEN "none" ELSE srvOutcome[ec]]
    /\ srvDrained' = [srvDrained EXCEPT ![e] = 0]

MayErase(e) == Drained(e) \/ Bug = "erase-undrained"

\* Another epoch of this client_id takes the server session (another window, or a relaunch while
\* this one reconnects). This window's connection is gone, so its wires are lost and it will say
\* hello again; its record is erased by supersede only when drained (write_dedup_unlocked), else
\* trimmed, which changes nothing this model tracks. (AppSync.tla: the stream's wires are lost too.)
SessionTakenCmd ==
    /\ takes < 1
    /\ takes' = takes + 1
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ winNeedsHello' = TRUE /\ winUnsent' = winPendingCmds /\ winProbe' = (winPendingCmds # {})
    /\ srvKnown' = "none" /\ srvLastCmd' = 0 /\ srvMemFailed' = 0 /\ srvHeld' = {} /\ srvMemDrained' = 0
    /\ IF MayErase(clientEpoch) THEN Erased(clientEpoch) ELSE UNCHANGED durVars
    /\ UNCHANGED <<winNextCmd, winPendingCmds, cmdExecCount, fails, restarts, clientEpoch, connClient>>

\* The LRU cap drops this epoch's record while its session stays live on this server.
EvictRecord ==
    /\ takes < 1
    /\ srvDurableLastCmd[clientEpoch] > 0
    /\ MayErase(clientEpoch)
    /\ takes' = takes + 1
    /\ Erased(clientEpoch)
    /\ UNCHANGED <<winCmdVars, wireCmdVars, srvCmdVars, fails, restarts, clientEpoch, connClient>>

\* A link drop (AppSync.tla: the stream's wires are lost too). The session forgets this link's
\* hello and held commands (clear_link_buffers_unlocked).
LinkDropCmd ==
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ winNeedsHello' = TRUE /\ winUnsent' = winPendingCmds /\ winProbe' = (winPendingCmds # {})
    /\ srvKnown' = IF srvKnown = "hello" THEN "cmd" ELSE srvKnown
    /\ srvHeld' = {}
    /\ UNCHANGED <<winNextCmd, winPendingCmds, srvLastCmd, srvMemFailed, srvMemDrained, cmdExecCount,
                   durVars, cCtl>>

\* A server restart without handover: the session is forgotten, the records stay (AppSync.tla: the
\* stream's wires are lost too).
ServerRestartCmd ==
    /\ restarts < 1
    /\ restarts' = restarts + 1
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ winNeedsHello' = TRUE /\ winUnsent' = winPendingCmds /\ winProbe' = (winPendingCmds # {})
    /\ srvKnown' = "none" /\ srvLastCmd' = 0 /\ srvMemFailed' = 0 /\ srvHeld' = {} /\ srvMemDrained' = 0
    /\ UNCHANGED <<winNextCmd, winPendingCmds, cmdExecCount, durVars, fails, takes, clientEpoch, connClient>>

\* A window restart without handover: a new epoch, starting at seq 1; the old one never returns.
\* The stream is not touched here. In the code the new window also starts with an empty replica; the store half
\* reaches that pair (nothing applied, the stream clear) at any store state without this step.
WindowRestart ==
    /\ clientEpoch < 2
    /\ clientEpoch' = clientEpoch + 1
    /\ winNextCmd' = 0 /\ winPendingCmds' = {} /\ winNeedsHello' = TRUE /\ winUnsent' = {} /\ winProbe' = FALSE
    /\ cmdWire' = {} /\ ackWire' = {} /\ helloWire' = -1
    /\ srvKnown' = "none" /\ srvLastCmd' = 0 /\ srvMemFailed' = 0 /\ srvHeld' = {} /\ srvMemDrained' = 0
    /\ UNCHANGED <<cmdExecCount, durVars, fails, restarts, takes, connClient>>

ForeignHello(client_id, conn) ==
    /\ conn \in {1, 2}
    /\ client_id = 1
    /\ \E live \in {1, 2} : live # conn /\ connClient[live] = client_id
    /\ IF Bug = "accept-foreign-hello"
       THEN connClient' = [connClient EXCEPT ![conn] = client_id]
       ELSE UNCHANGED <<connClient>>
    /\ UNCHANGED <<cmdVars, fails, restarts, takes, clientEpoch>>

----------------------------------------------------------------------------
\* The queues toward the window (QueueFull).

\* ServerOptions::max_outbox_bytes, in replies: past it the server drops the link.
OutCap == 2

\* The server reads no commands: it is stopped at one it cannot hold before the hello, or its
\* queues toward the window are full (acks would have nowhere to go).
Stalled ==
    /\ cmdWire # {} /\ srvKnown # "hello" /\ Cardinality(srvHeld) >= HoldMax
    /\ Min(cmdWire) > (IF srvKnown = "none" THEN srvDurableLastCmd[clientEpoch] ELSE srvLastCmd) + 1
CmdSendBlocked == cmdWire # {} /\ (srvOutFull \/ Stalled)

FillOut ==
    /\ QueueFull /\ fills < 1 /\ ~srvOutFull
    /\ outQ' = 1 /\ fills' = fills + 1
    /\ UNCHANGED <<cmdVars, cCtl, dropBy>>

\* WindowSync::tick reads what the server sent. Bug "tick-skips-read" (the tick before): not while
\* its own command send is refused, which, with the server reading no commands, is for good.
WindowDrain ==
    /\ srvOutFull
    /\ Bug = "tick-skips-read" => ~CmdSendBlocked
    /\ outQ' = outQ - 1
    /\ UNCHANGED <<cmdVars, cCtl, fills, dropBy>>

\* A new link starts with empty queues.
NewLinkCmd == outQ' = 0 /\ dropBy' = "env" /\ UNCHANGED fills
\* A command read off sync.cmd with the link kept, and with the link dropped at the ack bound (the
\* outbox is empty then, so the new link's queues are too).
SExecCmd == ServerExecCmd(FALSE) /\ ~srvOutFull /\ UNCHANGED <<outQ, fills>>
SExecDropCmd == ServerExecCmd(TRUE) /\ ~srvOutFull /\ UNCHANGED <<outQ, fills>>
\* A peer on the link may ask again for a snapshot at any time (a resync request, or a hello that
\* claims nothing new, which costs the server as much): a window after a refused reply, or a buggy
\* or hostile one. It repeats the claim the server holds, so only the outbox sees it.
PeerHello ==
    /\ QueueFull /\ helloWire = -1 /\ ~winNeedsHello /\ srvKnown = "hello"
    /\ helloWire' = srvDrained[clientEpoch]
    /\ UNCHANGED <<winCmdVars, cmdWire, ackWire, srvCmdVars, durVars, cCtl, qVars>>
\* ServerSync reads sync.state (hellos, resync requests) only while none of its frames wait in the
\* outbox, as it reads sync.cmd only while no acks wait; so a peer's hellos cannot pile snapshot on
\* snapshot. Past max_outbox_bytes the link is dropped. Bugs: "no-state-gate" reads sync.state
\* anyway (the cap still bounds the outbox); "unbounded-outbox" has neither gate nor cap; and
\* "hello-seen-before-reply", the code before the outbox, had no gate either.
SHelloOverCap == outQ > 0 /\ Bug \in {"no-state-gate", "unbounded-outbox", "hello-seen-before-reply"}
                 /\ outQ + 1 > OutCap /\ Bug # "unbounded-outbox"
SHelloCmd ==
    \/ outQ = 0 /\ ServerRecvHello /\ UNCHANGED qVars
    \/ /\ outQ > 0 /\ Bug \in {"no-state-gate", "unbounded-outbox", "hello-seen-before-reply"}
       /\ ~(outQ + 1 > OutCap /\ Bug # "unbounded-outbox")
       /\ ServerRecvHello /\ outQ' = outQ + 1 /\ UNCHANGED <<fills, dropBy>>

----------------------------------------------------------------------------
\* The command half alone: every one of its steps, those a new link takes included.
CmdNext ==
    \/ (WindowSendHello /\ UNCHANGED qVars) \/ (WindowSendCmd /\ UNCHANGED qVars) \/ (WindowFlush /\ UNCHANGED qVars)
    \/ (WindowRecvAck /\ UNCHANGED qVars) \/ PeerHello
    \/ SHelloCmd \/ SExecCmd \/ SExecDropCmd
    \/ (SHelloOverCap /\ LinkDropCmd /\ NewLinkCmd)
    \/ ((SessionTakenCmd \/ ServerRestartCmd \/ WindowRestart \/ LinkDropCmd) /\ NewLinkCmd)
    \/ (EvictRecord /\ UNCHANGED qVars)
    \/ ((\E client_id \in {1}, conn \in {2} : ForeignHello(client_id, conn)) /\ UNCHANGED qVars)
    \/ FillOut \/ WindowDrain
CmdSpec == CmdInit /\ [][CmdNext]_cVars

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
\* The acks the server keeps above the window's reported watermark stay within the bound (the
\* command that crosses it is the last before the link drops). Checked once the hello is in: a
\* session entered from the durable record ("cmd") may start above it, as the record's drained mark
\* lags the window's, and runs nothing new until its hello trims the list (the hold above).
AcksBounded == srvKnown = "hello" => srvLastCmd - srvMemDrained <= AckMax + 1
\* The server's outbox stays within its cap.
OutboxBounded == outQ <= OutCap
NoForeignHello ==
    \A c1, c2 \in {1, 2} :
        (connClient[c1] # 0 /\ connClient[c1] = connClient[c2]) => c1 = c2
=============================================================================
