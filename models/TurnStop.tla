------------------------------ MODULE TurnStop ------------------------------
\* A turn's stop, end to end (docs/driver-protocol.md, rule 7): the person's stop (Command-Escape, a typed
\* /stop, `nexus-server stop-turn`, or /clear) reaches the server; the supervisor writes it to the driver once
\* (src/server/supervisor.cpp stopOpen); the driver interrupts the harness, ends the harness and every process group the
\* harness started (its tool commands, drivers/rpc/nexus_rpc/driver.py harness_tree, end_tree), and writes the turn's
\* done. The supervisor's stop deadline ends a driver that does not, and the turn is then cut.
\*
\* `Fault` plants one of today's failures, each a reversed witness (witnesses/WTurn*.cfg) that TLC must reject:
\*   "keylost"        the window's stop never reaches the server (2026-11-29: no stop action in the store)
\*   "toolsurvives"   the driver kills the harness's process group only; a tool command in a group of its own goes on
\*   "pipeheld"       ... and the driver then waits, without bound, for the harness's output, which that tool holds
\*   "stopkeepsqueue" the person's stop keeps the prompts queued for the next turn, and gives the words written into
\*                    the stopped turn and never taken in back as the next turn's prompt: what nexus did until
\*                    2026-12-10 (StopKeepsQueue), superseded by Glenn's "stop clears queued prompts" (StopClearsQueue)
\*   "heldtoend"      a message written into the running turn waits past a tool boundary for the turn's end
\*                    (2026-11-29: Glenn could not talk with Emma while she worked)
\*   "losesonstop"    a message written into the turn that the harness did not take in is dropped when the turn ends
\*   "endsunanswered" the turn ends without waiting for the harness's answer to a message written into it: it is
\*                    given back for the next turn, and the harness takes it in as well (Grok runs a late interject
\*                    as a turn of its own), so the AI reads it twice
\*   "interruptkills" a message the harness refused is delivered by interrupting the turn, and the interrupt ends the
\*                    harness and its sub-agents (2026-11-30: an empty Enter ended Rowan's child agents)
\*   "heldbehindagents" (Queues) once the turn's own prompt is answered, a message the server writes waits in the
\*                    driver while a prompt written into the turn still runs, which Antigravity keeps open for as long
\*                    as its sub-agents run (2026-12-02: Emma's mail from Glenn, Rowan and Stella held 59 and 22 min)
\*   "steerduringtool" (Queues) a message is written as a new session/prompt while a parent tool command runs, instead
\*                    of waiting in the driver for the tool boundary (2026-12-06: session/prompt queued invisibly
\*                    behind a 40 s parent tool query, producing an off-by-one delivery effect)
\*
\* Delivery into a running turn (docs/driver-protocol.md "Steering a turn"): a message the person or another AI sends
\* while the turn runs is written by the driver straight into the harness's running turn (`flight`: Codex and Muse
\* turn/steer, Grok _x.ai/interject, Antigravity a second session/prompt; drivers/rpc/nexus_rpc/driver.py
\* Turn.push_steers), or waits in the driver (`inbox`) while the turn is being stopped. The harness answers each:
\* taken in (`delivered`) or refused (`refused`, e.g. its turn had just ended). The driver ends the turn only once every
\* message written into it is answered (Turn.steered_end); what the harness did not take in is given back and is the
\* next turn's prompt, first in the queue, started at once, and the harness's sub-agents run on (`agents`): nothing but
\* the person's stop ends them. /clear discards them with the rest, on purpose. Between the harness completing its turn
\* and the driver's done the driver is "ending" (Turn.steered_end): it writes nothing more into the turn, and a message
\* the server writes then waits in the driver, for the next turn.
\*
\* `Queues` is a harness whose message into a running turn is a prompt of its own, which it runs after the prompts
\* before it, in order (Antigravity: a second session/prompt answers the one that runs and runs at once,
\* fixtures/antigravity-1.5.16-subagent-prompt-during.json; driver.py QUEUES). There the harness takes a message in
\* when every prompt ahead of it is answered (Complete for the turn's own, Answer for a message's), and the taken one
\* (`running`) keeps the harness's turn open until its own answer, which agy gives only once its sub-agents end. So
\* the driver writes into the turn for as long as any prompt of it is unanswered, "ending" or not (Turn.steered_end).
\*
\* The code is bound to this module by a trace check: drivers/rpc/turn_walk.py walks the real rpc driver (serve, Turn,
\* Codex's backend) over a fake Codex app server and writes a trace that TLC checks, under TurnStopTrace.tla, is a
\* behaviour of this spec.
EXTENDS Naturals

CONSTANTS MaxQueue, Fault, Queues

Faults == {"none", "keylost", "toolsurvives", "pipeheld", "stopkeepsqueue", "heldtoend", "losesonstop",
           "endsunanswered", "interruptkills", "heldbehindagents", "steerduringtool"}
ASSUME Fault \in Faults /\ MaxQueue \in Nat /\ Queues \in BOOLEAN

VARIABLES
    turn,       \* the supervisor's turn: "idle", "running", "stopping"
    asked,      \* a stop the person asked for in the window, not yet at the server
    driver,     \* the driver's turn: "idle", "working", "ending" (the harness's turn completed, its answers awaited),
                \* "cancelling" (stop read), "reaping" (harness ended)
    harness,    \* "none", "up", "dead"
    tool,       \* a tool command in a process group of its own: "none", "running"
    queue,      \* prompts queued for the next turn
    cut,        \* history: a turn ended by the supervisor's stop deadline, not by the driver's done
    inbox,      \* messages written into the running turn, waiting in the driver
    flight,     \* messages written into the harness's turn, not yet answered
    refused,    \* messages the harness refused, to be given back at the turn's end
    running,    \* Queues: a message the harness took in and runs as its turn, its answer not yet come (0 or 1)
    agents,     \* the harness's sub-agents: "none", "running"
    lost,       \* history: sub-agents ended by something other than the person's stop
    written,    \* history: messages written into turns, in all
    delivered,  \* history: taken in by the harness's running turn
    requeued,   \* history: kept for the next turn at a turn's end, untaken
    discarded,  \* history: discarded by /clear
    missed,     \* history: a tool boundary passed while a message waited in the turn
    pstop       \* ghost: the person's stop reached the server while this turn ran (Arrive): its give-back is dropped

msgs == <<inbox, flight, refused, running, written, delivered, requeued, discarded, missed>>
vars == <<turn, asked, driver, harness, tool, queue, cut, agents, lost, msgs, pstop>>

TypeOK ==
    /\ turn \in {"idle", "running", "stopping"}
    /\ asked \in BOOLEAN
    /\ driver \in {"idle", "working", "ending", "cancelling", "reaping"}
    /\ harness \in {"none", "up", "dead"}
    /\ tool \in {"none", "running"}
    /\ queue \in 0..(2 * MaxQueue)
    /\ cut \in BOOLEAN
    /\ inbox \in 0..MaxQueue /\ written \in 0..MaxQueue
    /\ flight \in 0..MaxQueue /\ refused \in 0..MaxQueue /\ running \in 0..1 /\ agents \in {"none", "running"} /\ lost \in BOOLEAN
    /\ delivered \in Nat /\ requeued \in Nat /\ discarded \in Nat /\ missed \in BOOLEAN /\ pstop \in BOOLEAN

Init ==
    /\ turn = "idle" /\ asked = FALSE /\ driver = "idle" /\ harness = "none" /\ tool = "none" /\ queue = 0
    /\ cut = FALSE /\ agents = "none" /\ lost = FALSE
    /\ inbox = 0 /\ flight = 0 /\ refused = 0 /\ running = 0
    /\ written = 0 /\ delivered = 0 /\ requeued = 0 /\ discarded = 0 /\ missed = FALSE /\ pstop = FALSE

\* A turn starts: the oldest queued prompt, if any, else one the person sent. Sub-agents of the turn before run on.
Start ==
    /\ turn = "idle" /\ driver = "idle"
    /\ turn' = "running" /\ driver' = "working" /\ harness' = "up" /\ tool' = "none"
    /\ queue' = IF queue > 0 THEN queue - 1 ELSE queue
    /\ UNCHANGED <<asked, cut, agents, lost, pstop>>
    /\ UNCHANGED msgs

\* The person queues a prompt for the next turn.
Queue ==
    /\ queue < MaxQueue
    /\ queue' = queue + 1
    /\ UNCHANGED <<turn, asked, driver, harness, tool, cut, agents, lost, pstop>>
    /\ UNCHANGED msgs

\* Queues: the harness's turn still runs a prompt written into it, though the turn's own prompt was answered.
PromptOpen == Queues /\ driver = "ending" /\ (running > 0 \/ flight > 0)

\* The harness runs a tool command (a shell command, an ssh that may never return).
RunTool ==
    /\ (driver = "working" \/ (PromptOpen /\ running > 0 /\ Fault # "endsunanswered")) /\ harness = "up" /\ tool = "none"
    /\ tool' = "running"
    /\ UNCHANGED <<turn, asked, driver, harness, queue, cut, agents, lost, pstop>>
    /\ UNCHANGED msgs

\* The harness starts a sub-agent (a Codex or Muse agent, a Grok or Antigravity worker), which may outlive the turn.
Spawn ==
    /\ driver = "working" /\ harness = "up" /\ agents = "none"
    /\ agents' = "running"
    /\ UNCHANGED <<turn, asked, driver, harness, tool, queue, cut, lost, pstop>>
    /\ UNCHANGED msgs

\* A sub-agent finishes by itself. Never assumed (no fairness).
AgentEnds ==
    /\ agents = "running"
    /\ agents' = "none"
    /\ UNCHANGED <<turn, asked, driver, harness, tool, queue, cut, lost, pstop>>
    /\ UNCHANGED msgs

\* Queues: a message held while a parent tool ran goes into flight as soon as the tool ends.
FlushAfterTool ==
    /\ Queues /\ harness = "up" /\ Fault # "heldtoend"
    /\ (driver = "working" \/ (PromptOpen /\ Fault # "heldbehindagents"))
    /\ flight = 0 /\ refused = 0 /\ inbox > 0

\* A tool command ends by itself, whether or not its harness still runs. Never assumed (no fairness). A message still
\* waiting in the driver while the turn works has passed a boundary it should have gone in at.
ToolEnds ==
    /\ tool = "running"
    /\ tool' = "none"
    /\ flight' = flight + (IF FlushAfterTool THEN 1 ELSE 0)
    /\ inbox' = inbox - (IF FlushAfterTool THEN 1 ELSE 0)
    /\ missed' = (missed \/ (driver = "working" /\ inbox' > 0 /\ flight' = 0 /\ refused = 0))
    /\ UNCHANGED <<turn, asked, driver, harness, queue, cut, agents, lost, pstop>>
    /\ UNCHANGED <<refused, running, written, delivered, requeued, discarded>>

\* A message the person or another AI sends while the turn runs (Drivers::preparePrompt, steer, an empty Enter's
\* TakeQueue): the driver writes it into the harness's running turn at once (on Queues, one un-taken prompt in flight
\* at a time once no parent tool runs), or, while the turn is being stopped, keeps it for the turn's end. With
\* "heldtoend" the driver holds it; with "heldbehindagents", once the turn's own prompt is answered, it holds it though
\* a prompt of the turn still runs; with "steerduringtool", Queues writes while a parent tool runs.
CanPushQueue == flight = 0 /\ refused = 0 /\ ~(Queues /\ tool = "running" /\ Fault # "steerduringtool")

Steer ==
    /\ turn = "running" /\ written < MaxQueue
    /\ written' = written + 1
    /\ IF harness = "up" /\ Fault # "heldtoend"
          /\ (driver = "working" \/ (PromptOpen /\ Fault # "heldbehindagents"))
          /\ CanPushQueue
       THEN flight' = flight + 1 /\ UNCHANGED inbox
       ELSE inbox' = inbox + 1 /\ UNCHANGED flight
    /\ UNCHANGED <<turn, asked, driver, harness, tool, queue, cut, agents, lost, pstop>>
    /\ UNCHANGED <<refused, running, delivered, requeued, discarded, missed>>

\* The harness takes a message into its running turn (Codex and Muse: the turn/steer result; Grok: interject queued;
\* Queues takes one in only by Complete or Answer).
PushAfterAccept == driver = "working" /\ turn = "running" /\ inbox > 0

Accept ==
    /\ ~Queues
    /\ flight > 0 /\ harness = "up" /\ driver \in {"working", "ending"}
    /\ flight' = IF PushAfterAccept THEN 1 ELSE 0
    /\ inbox' = IF PushAfterAccept THEN inbox - 1 ELSE inbox
    /\ delivered' = delivered + 1
    /\ UNCHANGED <<turn, asked, driver, harness, tool, queue, cut, agents, lost, pstop>>
    /\ UNCHANGED <<refused, running, written, requeued, discarded, missed>>

\* Queues: the prompt ahead is answered, the harness runs the oldest message written after it, if one is: taken in,
\* and the next message waiting in the driver, if any, is written into flight now.
TakeNext == /\ running' = IF flight > 0 THEN 1 ELSE 0
            /\ delivered' = delivered + (IF flight > 0 THEN 1 ELSE 0)
            /\ flight' = IF flight > 0
                         THEN (flight - 1) + (IF inbox > 0 /\ Fault # "heldbehindagents" THEN 1 ELSE 0)
                         ELSE 0
            /\ inbox' = IF flight > 0 /\ inbox > 0 /\ Fault # "heldbehindagents" THEN inbox - 1 ELSE inbox

\* Queues: the harness answers the message it runs, a prompt of its own (agy: once its sub-agents end, never assumed).
Answer ==
    /\ Queues /\ running > 0 /\ harness = "up" /\ driver = "ending" /\ tool = "none"
    /\ TakeNext
    /\ UNCHANGED <<turn, asked, driver, harness, tool, queue, cut, agents, lost, pstop>>
    /\ UNCHANGED <<refused, written, requeued, discarded, missed>>

\* The harness refuses one (Codex "no active turn to steer", Muse already_terminal): it stays the driver's, untaken.
Refuse ==
    /\ flight > 0 /\ harness = "up"
    /\ refused' = refused + 1
    /\ flight' = flight - 1
    /\ UNCHANGED inbox
    /\ UNCHANGED <<turn, asked, driver, harness, tool, queue, cut, agents, lost, pstop>>
    /\ UNCHANGED <<running, written, delivered, requeued, discarded, missed>>

\* "interruptkills": the driver delivers a refused message by interrupting the turn, and the interrupt ends the harness
\* with its sub-agents. Without the fault nothing interrupts a turn but the person's stop.
Interrupt ==
    /\ Fault = "interruptkills"
    /\ turn = "running" /\ driver = "working" /\ refused > 0
    /\ turn' = "stopping" /\ driver' = "cancelling"
    /\ lost' = (lost \/ agents = "running")
    /\ UNCHANGED <<asked, harness, tool, queue, cut, agents, pstop>>
    /\ UNCHANGED msgs

\* At a turn's end, what the harness did not take in (waiting in the driver, written but unanswered, or refused) is the
\* next turn's prompt, first (the server's giveBack at the done), and that turn starts at once.
Back == inbox + refused + flight
Requeue == /\ queue' = queue + (IF Fault = "losesonstop" THEN 0 ELSE Back)
           /\ requeued' = requeued + (IF Fault = "losesonstop" THEN 0 ELSE Back)
           /\ inbox' = 0 /\ flight' = 0 /\ refused' = 0 /\ running' = 0
           /\ delivered' = delivered + (IF Fault = "endsunanswered" THEN flight ELSE 0)
           /\ UNCHANGED <<written, discarded, missed>>

\* A turn the person's stop ended (pstop): what the harness did not take in is dropped as the queue is, never the next
\* turn's prompt (Glenn, 2026-12-10: "stop clears queued prompts"; Supervisor::giveBack of the blank slate's turn). The
\* person's words: another AI's message written into the turn is kept and held, which StopGrey.tla models (MailKept).
Drop == /\ discarded' = discarded + Back
        /\ inbox' = 0 /\ flight' = 0 /\ refused' = 0 /\ running' = 0
        /\ UNCHANGED <<queue, written, delivered, requeued, missed>>

\* What a stopped turn's end does with what was not taken in: dropped after the person's stop ("stopkeepsqueue": given
\* back, as before 2026-12-10).
StoppedBack == IF pstop /\ Fault # "stopkeepsqueue" THEN Drop ELSE Requeue

\* The harness completes its turn (Codex's turn/completed; Antigravity answers the turn's own prompt): the driver
\* writes nothing more into it (Turn.steered_end), but on Queues, which runs the next message written into it now.
Complete ==
    /\ turn = "running" /\ driver = "working" /\ tool = "none"
    /\ driver' = "ending"
    /\ IF Queues THEN TakeNext ELSE UNCHANGED <<inbox, running, flight, delivered>>
    /\ UNCHANGED <<turn, asked, harness, tool, queue, cut, agents, lost, pstop>>
    /\ UNCHANGED <<refused, written, requeued, discarded, missed>>

\* The turn ends by itself: the harness completed it, and the driver has every answer to what it wrote into it
\* (Turn.steered_end; "endsunanswered" does not wait). Its sub-agents run on.
Finish ==
    /\ turn = "running" /\ driver = "ending"
    /\ (flight = 0 /\ running = 0) \/ Fault = "endsunanswered"
    /\ turn' = "idle" /\ driver' = "idle" /\ harness' = "none"
    /\ Requeue
    /\ UNCHANGED <<asked, tool, cut, agents, lost, pstop>>

\* Command-Escape (or a typed /stop) on the AI's tab while its turn runs.
Press ==
    /\ turn = "running" /\ ~asked
    /\ asked' = TRUE
    /\ UNCHANGED <<turn, driver, harness, tool, queue, cut, agents, lost, pstop>>
    /\ UNCHANGED msgs

\* The stop reaches the server (Hub::apply, Hub::blankSlate, Supervisor::blankSlate) and the supervisor writes it to the
\* driver, which cancels the turn (driver.py serve, active.cancel()), whether the harness's turn runs or it awaits the
\* answers. The queue is dropped (Glenn, 2026-12-10, ~05:05 ET: "stop clears queued prompts"; "its a blank slate.
\* tabula rasa."), which supersedes "The queue is kept for the next turn".
Arrive ==
    /\ asked /\ Fault # "keylost"
    /\ asked' = FALSE
    /\ IF turn = "running"
       THEN /\ turn' = "stopping"
            /\ driver' = IF driver \in {"working", "ending"} THEN "cancelling" ELSE driver
       ELSE UNCHANGED <<turn, driver>>
    /\ queue' = IF Fault = "stopkeepsqueue" THEN queue ELSE 0
    /\ pstop' = (pstop \/ turn # "idle")
    /\ UNCHANGED <<harness, tool, cut, agents, lost>>
    /\ UNCHANGED msgs

\* /clear: it stops a running turn through the same stop and
\* discards what was queued, because /clear means start fresh (/help says so).
Clear ==
    /\ turn # "stopping"
    /\ queue' = 0
    /\ IF turn = "running"
       THEN /\ turn' = "stopping"
            /\ driver' = IF driver \in {"working", "ending"} THEN "cancelling" ELSE driver
       ELSE UNCHANGED <<turn, driver>>
    /\ inbox' = 0 /\ flight' = 0 /\ refused' = 0 /\ running' = 0
    /\ discarded' = discarded + inbox + flight + refused
    /\ UNCHANGED <<asked, harness, tool, cut, agents, lost, written, delivered, requeued, missed, pstop>>

\* The driver ends the harness (its interrupt, then SIGKILL to its group) and, but for the planted faults, every process
\* group the harness started, read before the harness was ended. The person's full stop ends the sub-agents too.
Cancel ==
    /\ driver = "cancelling"
    /\ driver' = "reaping" /\ harness' = "dead" /\ agents' = "none"
    /\ tool' = IF Fault \in {"toolsurvives", "pipeheld"} THEN tool ELSE "none"
    /\ UNCHANGED <<turn, asked, queue, cut, lost, pstop>>
    /\ UNCHANGED msgs

\* The driver reaps the harness and writes the turn's done. With "pipeheld" it first waits for the harness's output to
\* close, which an orphaned tool holds open.
Reap ==
    /\ driver = "reaping"
    /\ Fault = "pipeheld" => tool = "none"
    /\ driver' = "idle" /\ harness' = "none"
    /\ turn' = IF turn = "stopping" THEN "idle" ELSE turn
    /\ StoppedBack
    /\ pstop' = FALSE
    /\ UNCHANGED <<asked, tool, cut, agents, lost>>

\* The supervisor's stop deadline (Timing::stop): a driver that has not written the stopped turn's done is ended, and the
\* turn is cut. Only a driver stuck in its reaping reaches it.
Deadline ==
    /\ turn = "stopping" /\ driver = "reaping" /\ ~ENABLED Reap
    /\ turn' = "idle" /\ driver' = "idle" /\ harness' = "none" /\ cut' = TRUE
    /\ StoppedBack
    /\ pstop' = FALSE
    /\ UNCHANGED <<asked, tool, agents, lost>>

Next == Start \/ Queue \/ RunTool \/ Spawn \/ AgentEnds \/ ToolEnds \/ Steer \/ Accept \/ Answer \/ Refuse \/ Interrupt
        \/ Complete \/ Finish \/ Press \/ Arrive \/ Clear \/ Cancel \/ Reap \/ Deadline

Spec == Init /\ [][Next]_vars /\ WF_vars(Arrive) /\ WF_vars(Cancel) /\ WF_vars(Reap) /\ WF_vars(Deadline)
        /\ WF_vars(Complete) /\ WF_vars(Finish) /\ WF_vars(Accept \/ Refuse)

\* The spec without its fairness, which a finite trace cannot meet (TurnStopTrace.tla).
SafeSpec == Init /\ [][Next]_vars

\* ---- properties ----

\* No tool command runs outside a turn: a stopped turn's tools ended with it.
StopEndsTools == turn = "idle" => tool = "none"

\* The driver ends every stopped turn itself: the deadline never has to.
StopIsClean == ~cut

\* A stop the person asked for ends the turn, whatever its tool does (a tool is never assumed to end).
StopHonoured == asked ~> (turn = "idle")

\* A stop keeps the queued prompts: only /clear, on purpose, and a turn's start, taking one, make the queue shorter.
\* The person's stop clears the queue (Glenn, 2026-12-10, ~05:05 ET: "stop clears queued prompts"; this supersedes
\* StopKeepsQueue, "a stop keeps the queued prompts"): when it reaches the server the queue is empty, and the stopped
\* turn's end gives nothing back into it, so no turn opens from what the person queued or wrote before the stop. What
\* the person queues after it is their typing again, and goes.
StopClearsQueue == [][/\ (asked /\ ~asked' /\ Fault # "keylost") => queue' = 0
                     /\ (pstop /\ ~pstop') => queue' <= queue]_vars

\* No message written into a running turn waits in the driver past a tool boundary: it went into the harness's turn.
NotHeldAtBoundary == ~missed

\* Every message written into a turn is, exactly once, taken in by the harness, kept for the next turn, discarded by
\* /clear or the person's stop (Drop), or still on its way in the turn that runs.
DeliveredOnce == written = delivered + requeued + discarded + inbox + flight + refused

\* Queues: no message waits in the driver with nothing in flight while the harness's turn still runs a prompt written
\* into it with no parent tool command running, which agy keeps open for as long as its sub-agents run: one went in,
\* and the next follows behind it.
NotHeldBehindAgents == ~(PromptOpen /\ tool = "none" /\ flight = 0 /\ refused = 0 /\ inbox > 0)

\* Queues: no message is written as a new session/prompt while a parent tool command runs; it waits in the driver and
\* goes in at the tool's end.
NoSteerDuringQueueTool == [][(Queues /\ tool = "running" /\ tool' = "running") => flight' <= flight]_vars

\* Nothing but the person's stop (Command-Escape, /stop, /clear) ends the harness's sub-agents: a message written into a
\* turn, taken in or refused, never does.
KeepsAgents == ~lost
=============================================================================
