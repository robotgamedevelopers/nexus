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
\*   "stopdropsqueue" a stop discards the prompts queued for the next turn (only /clear may, on purpose)
\*   "heldtoend"      a message written into the running turn waits past a tool boundary for the turn's end
\*                    (2026-11-29: Glenn could not talk with Emma while she worked)
\*   "losesonstop"    a message written into the turn that no boundary took in is dropped when the turn ends
\*
\* Delivery into a running turn (docs/driver-protocol.md "Steering a turn"): a message the person or another AI sends
\* while the turn runs is written into it (`inbox`); the driver gives every one waiting to the AI with the next result
\* of a tool it serves (drivers/rpc/nexus_rpc/project_tools.py inbox), each once. One no boundary took in by the turn's
\* end is the next turn's prompt, first in the queue. /clear discards them with the rest, on purpose.
EXTENDS Naturals

CONSTANTS MaxQueue, Fault

Faults == {"none", "keylost", "toolsurvives", "pipeheld", "stopdropsqueue", "heldtoend", "losesonstop"}
ASSUME Fault \in Faults /\ MaxQueue \in Nat

VARIABLES
    turn,       \* the supervisor's turn: "idle", "running", "stopping"
    asked,      \* a stop the person asked for in the window, not yet at the server
    driver,     \* the driver's turn: "idle", "working", "cancelling" (stop read), "reaping" (harness ended)
    harness,    \* "none", "up", "dead"
    tool,       \* a tool command in a process group of its own: "none", "running"
    queue,      \* prompts queued for the next turn
    cut,        \* history: a turn ended by the supervisor's stop deadline, not by the driver's done
    inbox,      \* messages written into the running turn, not yet given the AI
    written,    \* history: messages written into turns, in all
    delivered,  \* history: given the AI at a tool boundary
    requeued,   \* history: kept for the next turn at a turn's end, untaken
    discarded,  \* history: discarded by /clear
    missed      \* history: a tool boundary passed while a message waited in the turn

msgs == <<inbox, written, delivered, requeued, discarded, missed>>
vars == <<turn, asked, driver, harness, tool, queue, cut, msgs>>

TypeOK ==
    /\ turn \in {"idle", "running", "stopping"}
    /\ asked \in BOOLEAN
    /\ driver \in {"idle", "working", "cancelling", "reaping"}
    /\ harness \in {"none", "up", "dead"}
    /\ tool \in {"none", "running"}
    /\ queue \in 0..(2 * MaxQueue)
    /\ cut \in BOOLEAN
    /\ inbox \in 0..MaxQueue /\ written \in 0..MaxQueue
    /\ delivered \in Nat /\ requeued \in Nat /\ discarded \in Nat /\ missed \in BOOLEAN

Init ==
    /\ turn = "idle" /\ asked = FALSE /\ driver = "idle" /\ harness = "none" /\ tool = "none" /\ queue = 0
    /\ cut = FALSE
    /\ inbox = 0 /\ written = 0 /\ delivered = 0 /\ requeued = 0 /\ discarded = 0 /\ missed = FALSE

\* A turn starts: the oldest queued prompt, if any, else one the person sent.
Start ==
    /\ turn = "idle" /\ driver = "idle"
    /\ turn' = "running" /\ driver' = "working" /\ harness' = "up" /\ tool' = "none"
    /\ queue' = IF queue > 0 THEN queue - 1 ELSE queue
    /\ UNCHANGED <<asked, cut>>
    /\ UNCHANGED msgs

\* The person queues a prompt for the next turn.
Queue ==
    /\ queue < MaxQueue
    /\ queue' = queue + 1
    /\ UNCHANGED <<turn, asked, driver, harness, tool, cut>>
    /\ UNCHANGED msgs

\* The harness runs a tool command (a shell command, an ssh that may never return).
RunTool ==
    /\ driver = "working" /\ harness = "up" /\ tool = "none"
    /\ tool' = "running"
    /\ UNCHANGED <<turn, asked, driver, harness, queue, cut>>
    /\ UNCHANGED msgs

\* A tool command ends by itself, whether or not its harness still runs. Never assumed (no fairness).
ToolEnds ==
    /\ tool = "running"
    /\ tool' = "none"
    /\ IF driver = "working" /\ Fault # "heldtoend"
       THEN /\ delivered' = delivered + inbox /\ inbox' = 0 /\ UNCHANGED missed
       ELSE /\ missed' = (missed \/ (driver = "working" /\ inbox > 0)) /\ UNCHANGED <<inbox, delivered>>
    /\ UNCHANGED <<turn, asked, driver, harness, queue, cut, written, requeued, discarded>>

\* A message the person or another AI sends while the turn runs, written into it (Drivers::preparePrompt, steer).
Steer ==
    /\ turn = "running" /\ written < MaxQueue
    /\ inbox' = inbox + 1 /\ written' = written + 1
    /\ UNCHANGED <<turn, asked, driver, harness, tool, queue, cut, delivered, requeued, discarded, missed>>

\* At a turn's end, what no boundary took in is the next turn's prompt, first (the supervisor at the done).
Requeue == /\ queue' = queue + (IF Fault = "losesonstop" THEN 0 ELSE inbox)
           /\ requeued' = requeued + (IF Fault = "losesonstop" THEN 0 ELSE inbox)
           /\ inbox' = 0
           /\ UNCHANGED <<written, delivered, discarded, missed>>

\* The turn ends by itself: the harness completed it.
Finish ==
    /\ turn = "running" /\ driver = "working" /\ tool = "none"
    /\ turn' = "idle" /\ driver' = "idle" /\ harness' = "none"
    /\ Requeue
    /\ UNCHANGED <<asked, tool, cut>>

\* Command-Escape (or a typed /stop) on the AI's tab while its turn runs.
Press ==
    /\ turn = "running" /\ ~asked
    /\ asked' = TRUE
    /\ UNCHANGED <<turn, driver, harness, tool, queue, cut>>
    /\ UNCHANGED msgs

\* The stop reaches the server (Hub::apply, Drivers::stop, Supervisor::stop) and the supervisor writes it to the driver,
\* which cancels the turn (driver.py serve, active.cancel()). The queue is kept for the next turn.
Arrive ==
    /\ asked /\ Fault # "keylost"
    /\ asked' = FALSE
    /\ IF turn = "running"
       THEN /\ turn' = "stopping"
            /\ driver' = IF driver = "working" THEN "cancelling" ELSE driver
       ELSE UNCHANGED <<turn, driver>>
    /\ queue' = IF Fault = "stopdropsqueue" THEN 0 ELSE queue
    /\ UNCHANGED <<harness, tool, cut>>
    /\ UNCHANGED msgs

\* /clear: the one deliberate exception to keeping the queue. It stops a running turn through the same stop and
\* discards what was queued, because /clear means start fresh (/help says so).
Clear ==
    /\ turn # "stopping"
    /\ queue' = 0
    /\ IF turn = "running"
       THEN /\ turn' = "stopping"
            /\ driver' = IF driver = "working" THEN "cancelling" ELSE driver
       ELSE UNCHANGED <<turn, driver>>
    /\ inbox' = 0 /\ discarded' = discarded + inbox
    /\ UNCHANGED <<asked, harness, tool, cut, written, delivered, requeued, missed>>

\* The driver ends the harness (its interrupt, then SIGKILL to its group) and, but for the planted faults, every process
\* group the harness started, read before the harness was ended.
Cancel ==
    /\ driver = "cancelling"
    /\ driver' = "reaping" /\ harness' = "dead"
    /\ tool' = IF Fault \in {"toolsurvives", "pipeheld"} THEN tool ELSE "none"
    /\ UNCHANGED <<turn, asked, queue, cut>>
    /\ UNCHANGED msgs

\* The driver reaps the harness and writes the turn's done. With "pipeheld" it first waits for the harness's output to
\* close, which an orphaned tool holds open.
Reap ==
    /\ driver = "reaping"
    /\ Fault = "pipeheld" => tool = "none"
    /\ driver' = "idle" /\ harness' = "none"
    /\ turn' = IF turn = "stopping" THEN "idle" ELSE turn
    /\ Requeue
    /\ UNCHANGED <<asked, tool, cut>>

\* The supervisor's stop deadline (Timing::stop): a driver that has not written the stopped turn's done is ended, and the
\* turn is cut. Only a driver stuck in its reaping reaches it.
Deadline ==
    /\ turn = "stopping" /\ driver = "reaping" /\ ~ENABLED Reap
    /\ turn' = "idle" /\ driver' = "idle" /\ harness' = "none" /\ cut' = TRUE
    /\ Requeue
    /\ UNCHANGED <<asked, tool>>

Next == Start \/ Queue \/ RunTool \/ ToolEnds \/ Steer \/ Finish \/ Press \/ Arrive \/ Clear \/ Cancel \/ Reap \/ Deadline

Spec == Init /\ [][Next]_vars /\ WF_vars(Arrive) /\ WF_vars(Cancel) /\ WF_vars(Reap) /\ WF_vars(Deadline)
        /\ WF_vars(Finish)

\* ---- properties ----

\* No tool command runs outside a turn: a stopped turn's tools ended with it.
StopEndsTools == turn = "idle" => tool = "none"

\* The driver ends every stopped turn itself: the deadline never has to.
StopIsClean == ~cut

\* A stop the person asked for ends the turn, whatever its tool does (a tool is never assumed to end).
StopHonoured == asked ~> (turn = "idle")

\* A stop keeps the queued prompts: only /clear, on purpose, and a turn's start, taking one, make the queue shorter.
StopKeepsQueue == [][queue' < queue => (Clear \/ (Start /\ queue' = queue - 1))]_vars

\* No message written into a running turn waits past a tool boundary: it goes to the AI there.
NotHeldAtBoundary == ~missed

\* Every message written into a turn is, exactly once, given the AI, kept for the next turn, discarded by /clear (the
\* one deliberate exception), or still waits in the turn that runs.
DeliveredOnce == written = delivered + requeued + discarded + inbox
=============================================================================
