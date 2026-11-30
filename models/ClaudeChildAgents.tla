--------------------------- MODULE ClaudeChildAgents ---------------------------
\* The child agents the Claude driver counts (drivers/claude/src/driver.ts, Driver.children and take), the count it
\* writes (docs/driver-protocol.md, child-agents) and the count nexus-server holds for them (Supervisor::childAgents_,
\* one state-cursor cell each beside the AI in its turn).
\*
\* The harness is Claude Code under the Agent SDK, one process per driver harness (it lives across turns). It reports
\* each task it runs with a task_started (task_id, run_id, task_type; a subagent is local_agent, a shell local_bash, an
\* "ambient" task is housekeeping and no activity) and its end with a task_notification naming the same run; the SDK's
\* stream is in order. Measured on Claude Code 2.1.322 (the SDK 0.3.322's own CLI) against a scripted Messages API:
\* agents run in the background unless the Agent call asks for the foreground; a foreground agent blocks the parent's
\* turn, a background one outlives it and its result starts a turn of Claude's own; an agent may spawn agents of its
\* own; an interrupt of the parent's turn stops every agent and shell it ran, foreground and background, each with a
\* task_notification (status stopped); every start and end was reported. A finished agent may be given work again
\* (SendMessage): the same task_id with a new run_id. A notification can arrive for a run older than the one the
\* driver holds (a late frame, the SDK's run_id documentation): it must not end the newer run.
\*
\* The driver keeps the counted tasks by task_id with their run, writes the number when it changes, and on a new
\* harness (launch: a changed credential, a lost --resume id) drops them all and writes zero: the old process, and every
\* agent in it, is gone, and the new one reports nothing of them. The driver's lines reach the server in order. The
\* driver can crash; its harness ends with it, and the server resets the count when it sees the exit.
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Agents,     \* tasks that are child agents (local_agent, not ambient)
    Others,     \* tasks that are not (a shell, an ambient task): never counted
    MaxRun,     \* runs per task: its first, and each time it is given work again
    MaxWork,    \* starts in all (bounds the state space)
    MaxLate     \* late notifications for an older run

Tasks == Agents \cup Others
ASSUME Agents \cap Others = {}

VARIABLES
    turn,       \* the parent runs a turn (the person's, or one of Claude's own for a background result)
    live,       \* the tasks running in the harness
    bg,         \* the running tasks in the background (they outlive the parent's turn)
    run,        \* each task's latest run, 0 before its first
    work,       \* starts so far
    late,       \* late notifications so far
    known,      \* the driver's counted tasks: each task's run, 0 for none (Driver.children)
    reported,   \* the count the driver last wrote
    wrote,      \* what the last step wrote, in order
    dq,         \* the driver's lines to the server, in order
    sCount,     \* the server's count (Supervisor::childAgents_)
    up          \* the driver process is alive

vars == <<turn, live, bg, run, work, late, known, reported, wrote, dq, sCount, up>>
harness == <<turn, live, bg, run, work, late>>

Init ==
    /\ turn = FALSE /\ live = {} /\ bg = {} /\ run = [t \in Tasks |-> 0] /\ work = 0 /\ late = 0
    /\ known = [t \in Tasks |-> 0] /\ reported = 0 /\ wrote = <<>> /\ dq = <<>> /\ sCount = 0 /\ up = TRUE

Held(k) == Cardinality({t \in Tasks : k[t] # 0})

\* The driver writes the count when its number changes (each message is one write at most).
Write(k) ==
    LET n == Held(k) IN
    /\ known' = k
    /\ IF n = reported THEN UNCHANGED reported /\ wrote' = <<>> ELSE reported' = n /\ wrote' = <<n>>
    /\ dq' = dq \o wrote'

\* The driver's reading of a start: counted only when the driver counts the task's kind (all: every task).
Started(t, r, all) == IF all \/ t \in Agents THEN [known EXCEPT ![t] = r] ELSE known

\* The driver's reading of an end of run r: it ends the task only when it holds that run (anyRun: any run).
Ended(k, t, r, anyRun) == IF k[t] # 0 /\ (anyRun \/ k[t] = r) THEN [k EXCEPT ![t] = 0] ELSE k

\* Something may start a task: the parent in its turn, or an agent that runs.
Starter == turn \/ live \cap Agents # {}

\* A person's prompt, or a background agent's result, starts a turn of the parent.
Begin ==
    /\ up /\ ~turn
    /\ turn' = TRUE /\ wrote' = <<>>
    /\ UNCHANGED <<live, bg, run, work, late, known, reported, dq, sCount, up>>

\* A task's first run, in the foreground (b FALSE) or the background, read by the driver.
SpawnWith(t, b, all) ==
    /\ up /\ Starter /\ t \notin live /\ run[t] = 0 /\ work < MaxWork
    /\ live' = live \cup {t} /\ bg' = (IF b THEN bg \cup {t} ELSE bg \ {t}) /\ run' = [run EXCEPT ![t] = 1]
    /\ work' = work + 1
    /\ Write(Started(t, 1, all))
    /\ UNCHANGED <<turn, late, sCount, up>>

\* A finished agent given work again: the same task, a new run, always in the background.
ResumeWith(t, all) ==
    /\ up /\ Starter /\ t \in Agents /\ t \notin live /\ run[t] \in 1..(MaxRun - 1) /\ work < MaxWork
    /\ live' = live \cup {t} /\ bg' = bg \cup {t} /\ run' = [run EXCEPT ![t] = @ + 1] /\ work' = work + 1
    /\ Write(Started(t, run[t] + 1, all))
    /\ UNCHANGED <<turn, late, sCount, up>>

\* A foreground task goes to the background (Ctrl+B, the SDK's background control); nothing is written.
Background(t) ==
    /\ up /\ t \in live \ bg
    /\ bg' = bg \cup {t} /\ wrote' = <<>>
    /\ UNCHANGED <<turn, live, run, work, late, known, reported, dq, sCount, up>>

\* A task ends (completed or failed), with its notification.
FinishWith(t, anyRun) ==
    /\ up /\ t \in live
    /\ live' = live \ {t} /\ bg' = bg \ {t}
    /\ Write(Ended(known, t, run[t], anyRun))
    /\ UNCHANGED <<turn, run, work, late, sCount, up>>

\* A notification for an older run of a task arrives late.
LateWith(t, anyRun) ==
    /\ up /\ run[t] >= 2 /\ late < MaxLate
    /\ late' = late + 1
    /\ Write(Ended(known, t, run[t] - 1, anyRun))
    /\ UNCHANGED <<turn, live, bg, run, work, sCount, up>>

\* The parent's turn ends with its result; it waits on every foreground task, so only background ones run on.
TurnEnd ==
    /\ up /\ turn /\ live \subseteq bg
    /\ turn' = FALSE /\ wrote' = <<>>
    /\ UNCHANGED <<live, bg, run, work, late, known, reported, dq, sCount, up>>

\* A stop interrupts the parent's turn: every task ends, foreground and background, each with its notification, read
\* in turn; each one that ends a task the driver holds writes the count one lower.
InterruptWith(anyRun) ==
    /\ up /\ turn
    /\ LET k == [t \in Tasks |-> IF t \in live THEN Ended(known, t, run[t], anyRun)[t] ELSE known[t]]
           n == Held(known) - Held(k)
       IN /\ known' = k
          /\ wrote' = [i \in 1..n |-> Held(known) - i]
          /\ reported' = IF n = 0 THEN reported ELSE Held(k)
          /\ dq' = dq \o wrote'
    /\ turn' = FALSE /\ live' = {} /\ bg' = {}
    /\ UNCHANGED <<run, work, late, sCount, up>>

\* A new harness: the old process ends, with every task in it and no notification; the driver drops what it held
\* (clear: the code's launch; a witness keeps it) and writes zero.
RelaunchWith(clear) ==
    /\ up
    /\ live' = {} /\ bg' = {}
    /\ IF clear THEN Write([t \in Tasks |-> 0]) ELSE UNCHANGED <<known, reported, dq>> /\ wrote' = <<>>
    /\ UNCHANGED <<turn, run, work, late, sCount, up>>

\* The server reads the driver's next line.
Serve ==
    /\ dq # <<>>
    /\ sCount' = Head(dq) /\ dq' = Tail(dq) /\ wrote' = <<>>
    /\ UNCHANGED <<turn, live, bg, run, work, late, known, reported, up>>

\* The driver crashes; its harness and every task end with it. What it wrote before is still read.
Crash ==
    /\ up
    /\ up' = FALSE /\ turn' = FALSE /\ live' = {} /\ bg' = {} /\ known' = [t \in Tasks |-> 0] /\ reported' = 0
    /\ wrote' = <<>>
    /\ UNCHANGED <<run, work, late, dq, sCount>>

\* The server sees the exit (Supervisor::exited resets the count) and starts the driver again.
Restart ==
    /\ ~up /\ dq = <<>>
    /\ up' = TRUE /\ sCount' = 0 /\ wrote' = <<>>
    /\ UNCHANGED <<turn, live, bg, run, work, late, known, reported, dq>>

NextWith(all, anyRun, clear) ==
    \/ Begin \/ TurnEnd \/ InterruptWith(anyRun) \/ RelaunchWith(clear) \/ Serve \/ Crash \/ Restart
    \/ \E t \in Tasks : \/ \E b \in BOOLEAN : SpawnWith(t, b, all)
                        \/ ResumeWith(t, all) \/ Background(t) \/ FinishWith(t, anyRun) \/ LateWith(t, anyRun)

Next == NextWith(FALSE, FALSE, TRUE)

Spec == Init /\ [][Next]_vars /\ WF_vars(Serve) /\ WF_vars(Restart)

\* Without the fairness: what a finite code trace is checked against.
SafeSpec == Init /\ [][Next]_vars

TypeOK ==
    /\ turn \in BOOLEAN /\ up \in BOOLEAN
    /\ live \subseteq Tasks /\ bg \subseteq live
    /\ run \in [Tasks -> 0..MaxRun] /\ known \in [Tasks -> 0..MaxRun]
    /\ work \in 0..MaxWork /\ late \in 0..MaxLate
    /\ reported \in 0..Cardinality(Tasks) /\ sCount \in 0..Cardinality(Tasks)

LiveAgents == live \cap Agents

\* The driver holds exactly the agents running, each with its current run.
DriverExact == up => \A t \in Tasks : known[t] = IF t \in LiveAgents THEN run[t] ELSE 0

\* What the driver last wrote is the number it holds.
ReportedHeld == up => reported = Held(known)

\* Once the lines in flight are read, the server's count is the number of agents running: no more, no fewer.
ShownExact == up /\ dq = <<>> => sCount = Cardinality(LiveAgents)

\* With no agent running, the count goes back to zero (or an agent starts again).
ReturnsToZero == [](LiveAgents = {} => <>(sCount = 0 \/ LiveAgents # {}))

\* Deliberate faults, each a driver this model must reject. AllTasks counts every task, a shell or an ambient task too;
\* AnyRun ends a task on a notification for any of its runs; NoClear keeps what it held across a new harness.
AllTasksSpec == Init /\ [][NextWith(TRUE, FALSE, TRUE)]_vars
AnyRunSpec == Init /\ [][NextWith(FALSE, TRUE, TRUE)]_vars
NoClearSpec == Init /\ [][NextWith(FALSE, FALSE, FALSE)]_vars
=============================================================================
