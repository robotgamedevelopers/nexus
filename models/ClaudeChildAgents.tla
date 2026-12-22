--------------------------- MODULE ClaudeChildAgents ---------------------------
\* The background work the Claude driver reports (drivers/claude/src/driver.ts: Driver.children, take, syncBusy,
\* stopOwn), the lines it writes for it (docs/driver-protocol.md: child-agents, busy, and each turn's done) and the view
\* nexus-server holds from them (Supervisor::childAgents_, its busy, its open turn). The server shows the AI grey,
\* stopped and waiting for input, only with no turn open, a count of zero and busy false; GreyMeansStopped says that
\* is then true of Claude.
\*
\* The harness is Claude Code under the Agent SDK, one process per driver harness (it lives across turns). It reports
\* each task it runs with a task_started (task_id, run_id, task_type, is_backgrounded; a subagent is local_agent, a
\* shell local_bash, an "ambient" task is housekeeping and no activity) and its end with a task_notification naming the
\* same run; the SDK's stream is in order. Measured on Claude Code 2.1.322 (the SDK 0.3.322's own CLI) against a
\* scripted Messages API (drivers/claude/test/fixtures): agents run in the background unless the Agent call asks for the
\* foreground, and a shell when its Bash call asks for run_in_background (a foreground shell is a task too, once it has
\* run a while); a foreground task blocks the parent's turn, a background one outlives it; an agent may spawn agents of
\* its own; an interrupt of the parent's turn stops every agent and shell it ran, each with a task_notification (status
\* stopped). Each turn of the main thread is one or more requests, each announced by a status "requesting". A
\* background task's end (completed or failed) is queued for the main thread: the next request takes it, or, with no
\* request to come, Claude begins a turn of its own for it within milliseconds of the turn's result or of the end
\* (bgshell, bgwake, race, fail); a request that began before the end does not take it (race), one after does (inturn).
\* A task stopped (stopTask) wakes nothing (stopidle). A finished agent may be given work again: the same task_id with a
\* new run_id; a notification can arrive for a run older than the one the driver holds, and must not end the newer run.
\*
\* The driver counts every agent, and every other non-ambient task while it is in the background; it writes the count
\* when it changes. It is busy with no Nexus turn open while Claude runs a turn (from a "requesting" to the turn's
\* result) or has results queued (from a background task's end to the next "requesting"); it writes busy when that
\* changes, a rise before a count it writes in the same step, a fall after, and both before the turn's done. A stop with
\* no turn open stops every counted task and interrupts a turn of Claude's own. On a new harness (a changed credential,
\* a lost --resume id) it stops the old one's background commands, drops its tasks and writes zero. The driver can
\* end (its input's end, a failure, a refusal): it stops each background command first, since one outlives Claude's
\* process (recorded), and its harness ends with it; the server resets the count, busy and the open turn when it sees
\* the exit.
\*
\* A workflow (the Workflow tool, task_type local_workflow) is one task whose agents have no task of their own: Claude
\* Code says them only in the whole progress list each task_progress of the workflow carries (drivers/claude/src/
\* workflows.ts). The driver counts a workflow as the agents it runs, one each, and once, as itself, while it runs none
\* (re-29452ec5: each workflow counted as one background program, its agents uncounted). Here a workflow is a shell
\* (Workflows), its running agents a number (inner) the harness changes while it runs, and the driver's reading of
\* them kin.
\*
\* Not modelled: a turn Claude begins with no task's end before it (a Monitor event, ScheduleWakeup, a cron); the
\* driver says busy from that turn's first "requesting", so the server may show grey for the moments before it.
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Agents,     \* tasks that are child agents (local_agent)
    Shells,     \* tasks that are not agents (a shell): counted only while in the background
    Ambient,    \* ambient (housekeeping) tasks: never counted, never queue a result
    MaxRun,     \* runs per task: its first, and each time it is given work again
    MaxWork,    \* starts in all (bounds the state space)
    MaxLate,    \* late notifications for an older run
    Workflows,  \* the shells that are workflows: counted as the agents they run
    MaxInner    \* the most agents a workflow runs at once

Tasks == Agents \cup Shells \cup Ambient
ASSUME Agents \cap Shells = {} /\ Agents \cap Ambient = {} /\ Shells \cap Ambient = {}
ASSUME Workflows \subseteq Shells /\ MaxInner \in Nat

VARIABLES
    turn,       \* Claude runs a turn (the person's, or one of its own)
    nexus,      \* a Nexus turn is open at the driver (a send it has not written the done of)
    prompt,     \* that turn's prompt waits for Claude to begin it
    pend,       \* Claude holds a background task's result that no request has taken yet
    live,       \* the tasks running in the harness
    bg,         \* the running tasks in the background (they outlive the parent's turn)
    run,        \* each task's latest run, 0 before its first
    work,       \* starts so far
    late,       \* late notifications so far
    known,      \* the driver's counted tasks: each task's run, 0 for none (Driver.children)
    queued,     \* the driver holds that Claude has a result queued (Driver.queued)
    reported,   \* the count the driver last wrote
    dbusy,      \* the busy the driver last wrote (Driver.busy)
    wrote,      \* what the last step wrote, in order: [k |-> "count" | "busy" | "done", n |-> number, or 1/0 for busy]
    dq,         \* the driver's lines to the server, in order
    sCount,     \* the server's count (Supervisor::childAgents_)
    sBusy,      \* the server's busy
    sOpen,      \* the server has a turn open (from its send to the done it reads)
    up,         \* the driver process is alive
    inner,      \* each workflow's running agents, in the harness (0 for any other task, or one not running)
    kin         \* the driver's reading of them, for the workflows it counts (Driver.workflows)

vars == <<turn, nexus, prompt, pend, live, bg, run, work, late, known, queued, reported, dbusy, wrote, dq, sCount, sBusy,
          sOpen, up, inner, kin>>

Init ==
    /\ turn = FALSE /\ nexus = FALSE /\ prompt = FALSE /\ pend = FALSE
    /\ live = {} /\ bg = {} /\ run = [t \in Tasks |-> 0] /\ work = 0 /\ late = 0
    /\ known = [t \in Tasks |-> 0] /\ queued = FALSE /\ reported = 0 /\ dbusy = FALSE /\ wrote = <<>> /\ dq = <<>>
    /\ sCount = 0 /\ sBusy = FALSE /\ sOpen = FALSE /\ up = TRUE
    /\ inner = [t \in Tasks |-> 0] /\ kin = [t \in Tasks |-> 0]

\* The sum of w over the tasks in S.
RECURSIVE SumOver(_, _)
SumOver(S, w) == IF S = {} THEN 0 ELSE LET t == CHOOSE x \in S : TRUE IN w[t] + SumOver(S \ {t}, w)

\* What each task counts for, given each workflow's running agents ki: a workflow running agents, that many; else one.
Weight(ki) == [t \in Tasks |-> IF t \in Workflows /\ ki[t] > 0 THEN ki[t] ELSE 1]

\* The driver's reading of the workflows' agents, for the tasks k holds only (Driver.childEntries reads them so).
Clip(k) == [t \in Tasks |-> IF k[t] = 0 THEN 0 ELSE kin[t]]

\* The count the driver writes for the tasks k holds (with ki its reading of their agents).
HeldW(k, ki) == SumOver({t \in Tasks : k[t] # 0}, Weight(ki))
Held(k) == HeldW(k, Clip(k))

\* The count lines of tasks S ending one by one, from a count of total.
RECURSIVE Downs(_, _, _)
Downs(S, total, w) == IF S = {} THEN <<>>
                      ELSE LET t == CHOOSE x \in S : TRUE
                           IN <<[k |-> "count", n |-> total - w[t]]>> \o Downs(S \ {t}, total - w[t], w)

\* The faults a witness or a faulty walk runs: a mode is a record of switches, all FALSE for the driver as written.
\*   all: counts every task (ambient ones and foreground shells too); anyRun: ends a task on any run's notification;
\*   noClear: keeps its tasks across a new harness; noShells: counts no shell, even in the background (main before
\*   busy); noBusy: never writes busy (main before busy). keepCommands: ends without stopping its background
\*   commands, which outlive Claude's process.
\*   flat: reads no workflow's agents, so a workflow counts once whatever it runs (main before re-29452ec5).
Good == [all |-> FALSE, anyRun |-> FALSE, noClear |-> FALSE, noShells |-> FALSE, noBusy |-> FALSE, keepCommands |-> FALSE,
         flat |-> FALSE]

\* Whether the driver counts task t, in the background or not.
Counts(t, inBg, mode) ==
    \/ mode.all
    \/ t \in Agents
    \/ (t \in Shells /\ inBg /\ ~mode.noShells)

\* The busy the driver holds: no Nexus turn open, and Claude in a turn or with a result queued.
BusyOf(nx, tn, p, mode) == ~mode.noBusy /\ ~nx /\ (tn \/ p)

Line(k, n) == [k |-> k, n |-> n]
B(b) == IF b THEN 1 ELSE 0

\* The driver's writes for one step: busy when it rises, the count when it changes, busy when it falls, then the done.
\* EmitK: with ki the driver's reading of its workflows' agents after the step; Emit keeps it for the tasks still held.
EmitK(k, ki, busy, done) ==
    LET rise == IF busy /\ ~dbusy THEN <<Line("busy", 1)>> ELSE <<>>
        cnt == IF HeldW(k, ki) # reported THEN <<Line("count", HeldW(k, ki))>> ELSE <<>>
        fall == IF ~busy /\ dbusy THEN <<Line("busy", 0)>> ELSE <<>>
        fin == IF done THEN <<Line("done", 0)>> ELSE <<>>
    IN /\ known' = k /\ kin' = ki /\ reported' = HeldW(k, ki) /\ dbusy' = busy
       /\ wrote' = rise \o cnt \o fall \o fin
       /\ dq' = dq \o wrote'
Emit(k, busy, done) == EmitK(k, Clip(k), busy, done)

\* The driver's reading of a start, in the background (b) or not.
Started(t, r, b, mode) == IF Counts(t, b, mode) THEN [known EXCEPT ![t] = r] ELSE known

\* The driver's reading of an end of run r: it ends the task only when it holds that run (anyRun: any run).
Ended(k, t, r, mode) == IF k[t] # 0 /\ (mode.anyRun \/ k[t] = r) THEN [k EXCEPT ![t] = 0] ELSE k

\* Something may start a task: Claude in a turn, or an agent that runs.
Starter == turn \/ live \cap Agents # {}

\* The server opens a turn: the person's prompt, or a wake's. The driver reads the send at once (busy falls).
SendWith(mode) ==
    /\ up /\ ~sOpen /\ ~nexus
    /\ sOpen' = TRUE /\ nexus' = TRUE /\ prompt' = TRUE
    /\ Emit(known, BusyOf(TRUE, turn, queued, mode), FALSE)
    /\ UNCHANGED <<turn, pend, live, bg, run, work, late, queued, sCount, sBusy, up, inner>>

\* Claude begins a turn: the open turn's prompt, or one of its own for a queued result; its first request takes what
\* is queued.
BeginWith(mode) ==
    /\ up /\ ~turn /\ (prompt \/ pend)
    /\ turn' = TRUE /\ prompt' = FALSE /\ pend' = FALSE /\ queued' = FALSE
    /\ Emit(known, BusyOf(nexus, TRUE, FALSE, mode), FALSE)
    /\ UNCHANGED <<nexus, live, bg, run, work, late, sCount, sBusy, sOpen, up, inner>>

\* Another request of the turn (after a tool call): it takes what is queued.
RequestWith(mode) ==
    /\ up /\ turn /\ pend
    /\ pend' = FALSE /\ queued' = FALSE
    /\ Emit(known, BusyOf(nexus, TRUE, FALSE, mode), FALSE)
    /\ UNCHANGED <<turn, nexus, prompt, live, bg, run, work, late, sCount, sBusy, sOpen, up, inner>>

\* A task's first run, in the foreground (b FALSE) or the background, read by the driver.
SpawnWith(t, b, mode) ==
    /\ up /\ Starter /\ t \notin live /\ run[t] = 0 /\ work < MaxWork /\ (t \in Workflows => b)
    /\ live' = live \cup {t} /\ bg' = (IF b THEN bg \cup {t} ELSE bg \ {t}) /\ run' = [run EXCEPT ![t] = 1]
    /\ work' = work + 1 /\ inner' = [inner EXCEPT ![t] = 0]
    /\ Emit(Started(t, 1, b, mode), dbusy, FALSE)
    /\ UNCHANGED <<turn, nexus, prompt, pend, late, queued, sCount, sBusy, sOpen, up>>

\* A finished task run again: an agent given work again (the same task, a new run, always in the background), or a
\* shell run again in the foreground or the background (the walk's way to run many shells with one task).
ResumeWith(t, b, mode) ==
    /\ up /\ Starter /\ t \in Agents \cup Shells /\ (t \in Agents \cup Workflows => b)
    /\ t \notin live /\ run[t] \in 1..(MaxRun - 1) /\ work < MaxWork
    /\ live' = live \cup {t} /\ bg' = (IF b THEN bg \cup {t} ELSE bg \ {t})
    /\ run' = [run EXCEPT ![t] = @ + 1] /\ work' = work + 1 /\ inner' = [inner EXCEPT ![t] = 0]
    /\ Emit(Started(t, run[t] + 1, b, mode), dbusy, FALSE)
    /\ UNCHANGED <<turn, nexus, prompt, pend, late, queued, sCount, sBusy, sOpen, up>>

\* A foreground task goes to the background (task_updated is_backgrounded): a shell counts from then on.
BackgroundWith(t, mode) ==
    /\ up /\ t \in live \ bg
    /\ bg' = bg \cup {t}
    /\ Emit(IF known[t] = 0 /\ Counts(t, TRUE, mode) THEN [known EXCEPT ![t] = run[t]] ELSE known, dbusy, FALSE)
    /\ UNCHANGED <<turn, nexus, prompt, pend, live, run, work, late, queued, sCount, sBusy, sOpen, up, inner>>

\* A task ends with its notification: completed or failed (wakes), or stopped on its own (TaskStop: no wake). The end
\* of a non-ambient background task is queued for the main thread; the driver queues it as it ends a background task
\* it counts.
FinishWith(t, wakes, mode) ==
    /\ up /\ t \in live
    /\ live' = live \ {t} /\ bg' = bg \ {t}
    /\ LET q == wakes /\ t \in bg /\ t \notin Ambient
           k == Ended(known, t, run[t], mode)
           qd == wakes /\ t \in bg /\ known[t] # 0 /\ k[t] = 0
       IN /\ pend' = (pend \/ q)
          /\ queued' = (queued \/ qd)
          /\ Emit(k, BusyOf(nexus, turn, queued \/ qd, mode), FALSE)
    /\ UNCHANGED <<turn, nexus, prompt, run, work, late, sCount, sBusy, sOpen, up, inner>>

\* A notification for an older run of a task arrives late.
LateWith(t, mode) ==
    /\ up /\ run[t] >= 2 /\ late < MaxLate
    /\ late' = late + 1
    /\ Emit(Ended(known, t, run[t] - 1, mode), dbusy, FALSE)
    /\ UNCHANGED <<turn, nexus, prompt, pend, live, bg, run, work, queued, sCount, sBusy, sOpen, up, inner>>

\* Claude's turn ends with its result; it waits on every foreground task, so only background ones run on. The open
\* Nexus turn's prompt was in it: its done is written; a turn of Claude's own that ran before that prompt (a send that
\* crossed the wake) leaves the prompt to come.
TurnEndWith(mode) ==
    /\ up /\ turn /\ live \subseteq bg
    /\ turn' = FALSE
    /\ LET closes == nexus /\ ~prompt
       IN /\ nexus' = (nexus /\ ~closes)
          /\ Emit(known, BusyOf(nexus /\ ~closes, FALSE, queued, mode), closes)
    /\ UNCHANGED <<prompt, pend, live, bg, run, work, late, queued, sCount, sBusy, sOpen, up, inner>>

\* The person stops the open turn while Claude runs it: every task ends, foreground and background, each with its
\* notification (status stopped), read in turn; each one that ends a task the driver holds writes the count one lower.
\* The interrupted turn's result is its done; a result still queued survives the interrupt.
InterruptWith(mode) ==
    /\ up /\ nexus /\ turn
    /\ LET k == [t \in Tasks |-> IF t \in live THEN Ended(known, t, run[t], mode)[t] ELSE known[t]]
           gone == {t \in Tasks : known[t] # 0 /\ k[t] = 0}
           busy == BusyOf(FALSE, FALSE, queued, mode)
       IN /\ known' = k /\ kin' = Clip(k) /\ reported' = (IF gone = {} THEN reported ELSE Held(k)) /\ dbusy' = busy
          /\ wrote' = Downs(gone, Held(known), Weight(Clip(known)))
                      \o (IF busy # dbusy THEN <<Line("busy", B(busy))>> ELSE <<>>) \o <<Line("done", 0)>>
          /\ dq' = dq \o wrote'
    /\ turn' = FALSE /\ nexus' = FALSE /\ prompt' = FALSE /\ live' = {} /\ bg' = {}
    /\ UNCHANGED <<pend, run, work, late, queued, sCount, sBusy, sOpen, up, inner>>

\* The person's stop with no turn open, which the server sends while it shows a count or busy (Supervisor::stop): the
\* driver stops every counted task and interrupts a turn of Claude's own; with them end the tasks they ran. Their
\* notifications say stopped and queue nothing; a result already queued survives. The driver does nothing without it
\* (stop: FALSE, main before busy).
StopIdleWith(stop, mode) ==
    /\ up /\ ~sOpen /\ ~nexus /\ (sCount # 0 \/ sBusy)
    /\ IF stop
       THEN /\ LET k == [t \in Tasks |-> IF t \in live THEN Ended(known, t, run[t], mode)[t] ELSE known[t]]
                   gone == {t \in Tasks : known[t] # 0 /\ k[t] = 0}
                   busy == BusyOf(FALSE, FALSE, queued, mode)
               IN /\ known' = k /\ kin' = Clip(k) /\ reported' = (IF gone = {} THEN reported ELSE Held(k))
                  /\ dbusy' = busy
                  /\ wrote' = (IF busy /\ ~dbusy THEN <<Line("busy", 1)>> ELSE <<>>)
                              \o Downs(gone, Held(known), Weight(Clip(known)))
                              \o (IF ~busy /\ dbusy THEN <<Line("busy", 0)>> ELSE <<>>)
                  /\ dq' = dq \o wrote'
            /\ turn' = FALSE /\ live' = live \cap Ambient /\ bg' = bg \cap Ambient
       ELSE /\ wrote' = <<>> /\ UNCHANGED <<turn, live, bg, known, kin, reported, dbusy, dq>>
    /\ UNCHANGED <<nexus, prompt, pend, run, work, late, queued, sCount, sBusy, sOpen, up, inner>>

\* A new harness, taken when a turn's prompt is about to go in (a changed credential; a lost --resume id): the driver
\* stops the old process's background commands and closes it, which ends every task in it and anything it queued; the
\* driver drops what it held (noClear: keeps it) and writes zero.
RelaunchWith(mode) ==
    /\ up /\ nexus /\ prompt /\ ~turn
    /\ live' = {} /\ bg' = {} /\ pend' = FALSE /\ queued' = FALSE
    /\ IF mode.noClear
       THEN /\ wrote' = <<>> /\ UNCHANGED <<known, kin, reported, dbusy, dq>>
       ELSE Emit([t \in Tasks |-> 0], BusyOf(nexus, turn, FALSE, mode), FALSE)
    /\ UNCHANGED <<turn, nexus, prompt, run, work, late, sCount, sBusy, sOpen, up, inner>>

\* The server reads the driver's next line.
Serve ==
    /\ dq # <<>>
    /\ LET l == Head(dq) IN
          /\ sCount' = (IF l.k = "count" THEN l.n ELSE sCount)
          /\ sBusy' = (IF l.k = "busy" THEN l.n = 1 ELSE sBusy)
          /\ sOpen' = (IF l.k = "done" THEN FALSE ELSE sOpen)
    /\ dq' = Tail(dq) /\ wrote' = <<>>
    /\ UNCHANGED <<turn, nexus, prompt, pend, live, bg, run, work, late, known, queued, reported, dbusy, up, inner, kin>>

\* The driver ends: it stops each background command, then its harness and every other task end with it. What it wrote
\* before is still read.
CrashWith(mode) ==
    /\ up
    /\ LET left == IF mode.keepCommands THEN live \cap bg \cap Shells ELSE {}
       IN up' = FALSE /\ turn' = FALSE /\ nexus' = FALSE /\ prompt' = FALSE /\ pend' = FALSE /\ live' = left /\ bg' = left
    /\ known' = [t \in Tasks |-> 0] /\ kin' = [t \in Tasks |-> 0] /\ queued' = FALSE /\ reported' = 0 /\ dbusy' = FALSE
    /\ wrote' = <<>>
    /\ UNCHANGED <<run, work, late, dq, sCount, sBusy, sOpen, inner>>

\* The server sees the exit (Supervisor::exited resets the count, busy and the turn) and starts the driver again.
Restart ==
    /\ ~up /\ dq = <<>>
    /\ up' = TRUE /\ sCount' = 0 /\ sBusy' = FALSE /\ sOpen' = FALSE /\ wrote' = <<>>
    /\ UNCHANGED <<turn, nexus, prompt, pend, live, bg, run, work, late, known, queued, reported, dbusy, dq, inner, kin>>

\* A workflow's running agents change (its task_progress), and the driver reads them (flat: never). Its agents may
\* change without end, each change a count line, so a configuration with a workflow bounds the lines in flight (DqBound).
ProgressWith(t, n, mode) ==
    /\ up /\ t \in live \cap Workflows /\ n # inner[t]
    /\ inner' = [inner EXCEPT ![t] = n]
    /\ EmitK(known, IF mode.flat \/ known[t] = 0 THEN Clip(known) ELSE [Clip(known) EXCEPT ![t] = n], dbusy, FALSE)
    /\ UNCHANGED <<turn, nexus, prompt, pend, live, bg, run, work, late, queued, sCount, sBusy, sOpen, up>>

NextWith(mode, stop) ==
    \/ SendWith(mode) \/ BeginWith(mode) \/ RequestWith(mode) \/ TurnEndWith(mode) \/ InterruptWith(mode)
    \/ StopIdleWith(stop, mode) \/ RelaunchWith(mode) \/ Serve \/ CrashWith(mode) \/ Restart
    \/ \E t \in Tasks : \/ \E b \in BOOLEAN : SpawnWith(t, b, mode) \/ FinishWith(t, b, mode)
                        \/ \E b \in BOOLEAN : ResumeWith(t, b, mode)
                        \/ BackgroundWith(t, mode) \/ LateWith(t, mode)
                        \/ \E n \in 0..MaxInner : ProgressWith(t, n, mode)

Next == NextWith(Good, TRUE)

Spec == Init /\ [][Next]_vars /\ WF_vars(Serve) /\ WF_vars(Restart)

\* Without the fairness: what a finite code trace is checked against.
SafeSpec == Init /\ [][Next]_vars

\* The state constraint for a configuration with a workflow: at most four lines in flight.
DqBound == Len(dq) <= 4

\* The most the count can be: every task a workflow running the most agents.
Cap == Cardinality(Tasks) * (MaxInner + 1)

TypeOK ==
    /\ turn \in BOOLEAN /\ nexus \in BOOLEAN /\ prompt \in BOOLEAN /\ pend \in BOOLEAN /\ up \in BOOLEAN
    /\ live \subseteq Tasks /\ bg \subseteq live
    /\ run \in [Tasks -> 0..MaxRun] /\ known \in [Tasks -> 0..MaxRun]
    /\ work \in 0..MaxWork /\ late \in 0..MaxLate
    /\ reported \in 0..Cap /\ sCount \in 0..Cap
    /\ inner \in [Tasks -> 0..MaxInner] /\ kin \in [Tasks -> 0..MaxInner]
    /\ queued \in BOOLEAN /\ dbusy \in BOOLEAN /\ sBusy \in BOOLEAN /\ sOpen \in BOOLEAN
    /\ prompt => nexus

\* The tasks the driver should count: every agent, and every shell in the background.
Counted == {t \in live : t \in Agents \/ (t \in Shells /\ t \in bg)}

\* The driver holds exactly the tasks it should count, each with its current run.
DriverExact == up => \A t \in Tasks : known[t] = IF t \in Counted THEN run[t] ELSE 0

\* The driver holds that a result is queued exactly when Claude holds one.
QueuedExact == up => queued = pend

\* What the driver last wrote is the number it holds.
ReportedHeld == up => reported = Held(known)

\* Once the lines in flight are read, the server's count is the number of tasks counted: no more, no fewer.
\* Once the lines in flight are read, the server's count is the number of tasks counted, each workflow as the agents it
\* runs (once with none): no more, no fewer.
ShownExact == up /\ dq = <<>> => sCount = SumOver(Counted, Weight(inner))

\* The driver's reading of each counted workflow's agents is the harness's.
InnerExact == up => kin = [t \in Tasks |-> IF t \in Counted \cap Workflows THEN inner[t] ELSE 0]

\* Once the lines in flight are read, the server's turn is the driver's, and its busy is Claude's own work.
OpenShown == up /\ dq = <<>> => sOpen = nexus
BusyShown == up /\ dq = <<>> => sBusy = (~nexus /\ (turn \/ pend))

\* Claude runs something of its own: a turn, a result it will begin one for, an agent, or a background task that is
\* activity.
Working == turn \/ pend \/ live \cap Agents # {} \/ (live \cap bg) \ Ambient # {}

\* The server shows grey: no turn open, a count of zero, busy false, with every line the driver wrote read.
Grey == up /\ dq = <<>> /\ ~sOpen /\ sCount = 0 /\ ~sBusy

\* Grey means Claude is stopped and waiting for input.
GreyMeansStopped == Grey => ~Working

\* Nothing Claude ran outlives the driver: once it has ended, no task of its harness runs.
EndStopsCommands == ~up => live = {}

\* With no agent running, the count goes back to zero (or an agent starts again).
ReturnsToZero == [](Counted = {} => <>(sCount = 0 \/ Counted # {}))

\* Deliberate faults, each a driver this model must reject. AllTasks counts every task; AnyRun ends a task on a
\* notification for any of its runs; NoClear keeps what it held across a new harness; Main is the driver before busy
\* (no shell counted, no busy written, a stop with no turn open ignored); NoBusy counts shells but never says busy.
AllTasksSpec == Init /\ [][NextWith([Good EXCEPT !.all = TRUE], TRUE)]_vars
AnyRunSpec == Init /\ [][NextWith([Good EXCEPT !.anyRun = TRUE], TRUE)]_vars
NoClearSpec == Init /\ [][NextWith([Good EXCEPT !.noClear = TRUE], TRUE)]_vars
MainSpec == Init /\ [][NextWith([Good EXCEPT !.noShells = TRUE, !.noBusy = TRUE], FALSE)]_vars
NoBusySpec == Init /\ [][NextWith([Good EXCEPT !.noBusy = TRUE], TRUE)]_vars
KeepCommandsSpec == Init /\ [][NextWith([Good EXCEPT !.keepCommands = TRUE], TRUE)]_vars
FlatSpec == Init /\ [][NextWith([Good EXCEPT !.flat = TRUE], TRUE)]_vars
=============================================================================
