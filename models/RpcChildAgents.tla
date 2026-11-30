---------------------------- MODULE RpcChildAgents ----------------------------
\* The child agents an rpc driver (drivers/rpc, Codex) counts, and the count nexus-server holds for them
\* (docs/driver-protocol.md, child-agents; Supervisor::childAgents_). The server shows one cell per active agent (the
\* AI in its turn and each child), and its drain counts a session with an open turn or a count above zero as working
\* (Supervisor::holdsWork, docs/builds.md Handover step 3).
\*
\* The harness (Codex's app server) runs one turn per driver turn: the driver starts it for the turn and reaps it
\* when the turn ends, however it ends, and every agent it spawned ends with it. A spawned agent starts once and may
\* be given work again after its turn ends. Codex reports each start and each new piece of work on the spawning
\* thread (a subAgentActivity item, kind started or interacted) before the agent's work could be reported done; the
\* report of an agent's end may never come. The harness's notifications reach the driver in order, and the driver's
\* lines reach the server in order (the pipes). The driver can crash at any point; the harness and its agents end
\* with it (its stdin closes), and the server resets the count when it sees the driver exit, then starts it again.
\*
\* Grok reports its sub-agents the same way (subagent_spawned, then subagent_finished, which may never come, on the
\* parent's session; backends.GrokAgents), so this spec covers it too.
\* Muse too: a subagent item on the root session whose controlStatus goes accepted or running (a start, or new work
\* given by subagent_send_message), then resultReady or closed, which may never come (backends.MuseAgents).
\* Antigravity too, with the end never reported: a completed invoke_subagent call on the parent's session starts
\* one, and only the turn's end (or a kill_all) ends it (backends.AntigravityAgents).
\*
\* backends.CodexAgents is the driver's set (known), Turn.child_agents its report (written when the number changes),
\* and Turn.run's finally its zero after the harness is reaped, written before the turn's done.
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Agents, MaxTurn, MaxWork

VARIABLES
    turns,      \* turns sent so far
    work,       \* times an agent was given work this turn (bounds the state space)
    open,       \* the driver has a turn open, with its harness running
    running,    \* the agents with work running in the harness
    spawned,    \* the agents spawned this turn
    hq,         \* the harness's notifications to the driver, in order
    known,      \* the driver's running agents (backends.CodexAgents.running)
    reported,   \* the count the driver last wrote (Turn.children)
    dq,         \* the driver's lines to the server, in order
    sOpen,      \* the server's open turn (Supervisor state_.openTurn != 0)
    sCount,     \* the server's count (Supervisor::childAgents_)
    up          \* the driver process is alive

vars == <<turns, work, open, running, spawned, hq, known, reported, dq, sOpen, sCount, up>>

Init ==
    /\ turns = 0 /\ work = 0 /\ open = FALSE /\ running = {} /\ spawned = {} /\ hq = <<>>
    /\ known = {} /\ reported = 0 /\ dq = <<>> /\ sOpen = FALSE /\ sCount = 0 /\ up = TRUE

\* The driver writes the count when its number changes.
Report(n) ==
    IF n = reported THEN UNCHANGED <<reported, dq>> ELSE reported' = n /\ dq' = Append(dq, [kind |-> "count", n |-> n])

\* The server sends a prompt; the driver starts the harness for it.
Send ==
    /\ up /\ ~sOpen /\ ~open /\ dq = <<>> /\ turns < MaxTurn
    /\ turns' = turns + 1 /\ work' = 0 /\ open' = TRUE /\ sOpen' = TRUE
    /\ spawned' = {} /\ known' = {} /\ hq' = <<>>
    /\ UNCHANGED <<running, reported, dq, sCount, up>>

\* The parent spawns an agent, or gives one whose work ended more work; Codex reports it on the parent's thread.
Start(a) ==
    /\ open /\ a \notin running /\ work < MaxWork
    /\ running' = running \cup {a} /\ spawned' = spawned \cup {a} /\ work' = work + 1
    /\ hq' = Append(hq, [kind |-> "start", agent |-> a])
    /\ UNCHANGED <<turns, open, known, reported, dq, sOpen, sCount, up>>

\* An agent's work ends; Codex may report it (completed, interrupted, its thread's turn/completed) or not.
Finish(a, told) ==
    /\ open /\ a \in running
    /\ running' = running \ {a}
    /\ hq' = IF told THEN Append(hq, [kind |-> "end", agent |-> a]) ELSE hq
    /\ UNCHANGED <<turns, work, open, spawned, known, reported, dq, sOpen, sCount, up>>

\* The parent's turn completes (whatever its status), with agents still running or not.
ParentDone ==
    /\ open /\ \A i \in DOMAIN hq : hq[i].kind # "done"
    /\ hq' = Append(hq, [kind |-> "done"])
    /\ UNCHANGED <<turns, work, open, running, spawned, known, reported, dq, sOpen, sCount, up>>

\* How the driver ends a turn: it reaps the harness (every agent ends), then writes zero, then done.
EndWith(zero) ==
    /\ open' = FALSE /\ running' = {} /\ hq' = <<>> /\ known' = {}
    /\ IF zero /\ reported # 0
       THEN reported' = 0 /\ dq' = dq \o <<[kind |-> "count", n |-> 0], [kind |-> "done"]>>
       ELSE UNCHANGED reported /\ dq' = Append(dq, [kind |-> "done"])

\* The driver takes the harness's next notification.
ReadWith(see, zero) ==
    /\ up /\ open /\ hq # <<>>
    /\ LET m == Head(hq) IN
       IF m.kind = "done" THEN EndWith(zero)
       ELSE LET k == IF ~see THEN known
                     ELSE IF m.kind = "start" THEN known \cup {m.agent} ELSE known \ {m.agent}
            IN /\ known' = k /\ hq' = Tail(hq) /\ Report(Cardinality(k)) /\ UNCHANGED <<open, running>>
    /\ UNCHANGED <<turns, work, spawned, sOpen, sCount, up>>

\* The turn ends another way: the harness fails, its RPC stream closes, or a stop cancels it.
FailWith(zero) ==
    /\ up /\ open
    /\ EndWith(zero)
    /\ UNCHANGED <<turns, work, spawned, sOpen, sCount, up>>

\* The server reads the driver's next line.
Serve ==
    /\ dq # <<>>
    /\ IF Head(dq).kind = "count" THEN sCount' = Head(dq).n /\ UNCHANGED sOpen ELSE sOpen' = FALSE /\ UNCHANGED sCount
    /\ dq' = Tail(dq)
    /\ UNCHANGED <<turns, work, open, running, spawned, hq, known, reported, up>>

\* The driver crashes; the harness and its agents end with it. What it wrote before is still read.
Crash ==
    /\ up
    /\ up' = FALSE /\ open' = FALSE /\ running' = {} /\ hq' = <<>> /\ known' = {} /\ reported' = 0
    /\ UNCHANGED <<turns, work, spawned, dq, sOpen, sCount>>

\* The server sees the exit (Supervisor::exited: the open turn is cut, the count reset) and starts the driver again.
Restart ==
    /\ ~up /\ dq = <<>>
    /\ up' = TRUE /\ sOpen' = FALSE /\ sCount' = 0
    /\ UNCHANGED <<turns, work, open, running, spawned, hq, known, reported, dq>>

NextWith(see, zero) ==
    \/ Send \/ ParentDone \/ Serve \/ Crash \/ Restart
    \/ \E a \in Agents : Start(a) \/ \E told \in BOOLEAN : Finish(a, told)
    \/ ReadWith(see, zero) \/ FailWith(zero)

Fairness(see, zero) ==
    /\ WF_vars(ParentDone) /\ WF_vars(ReadWith(see, zero)) /\ WF_vars(Serve) /\ WF_vars(Restart)

Spec == Init /\ [][NextWith(TRUE, TRUE)]_vars /\ Fairness(TRUE, TRUE)

TypeOK ==
    /\ turns \in 0..MaxTurn /\ work \in 0..MaxWork /\ open \in BOOLEAN /\ up \in BOOLEAN /\ sOpen \in BOOLEAN
    /\ running \subseteq Agents /\ spawned \subseteq Agents /\ known \subseteq Agents
    /\ reported \in 0..Cardinality(Agents) /\ sCount \in 0..Cardinality(Agents)

\* Notifications or lines still in flight.
Quiet == hq = <<>> /\ dq = <<>>

\* Drain never cuts an agent's work: while one runs, the server counts the session as working.
DrainSafe == running # {} => sOpen \/ sCount > 0

\* The driver's count never drops below the agents running: it has every agent whose start it has read.
NeverUnder == running \subseteq known \cup {hq[i].agent : i \in {j \in DOMAIN hq : hq[j].kind = "start"}}

\* What the server shows, once the lines in flight are read, is at least the number of agents running.
ShownCovers == Quiet => sCount >= Cardinality(running)

\* A count never outlives its turn: once the server has the turn's done, or the driver's exit, it holds zero.
ZeroWhenIdle == ~sOpen => sCount = 0

\* And so it never stays above zero forever: every count is followed by zero.
CountSettles == [](sCount > 0 => <>(sCount = 0))

\* Deliberate faults, each a driver this model must reject. ZeroOnSuccess is the driver before this model: zero only
\* when the parent's turn completed, none when the turn failed or was stopped. Blind is the driver before Codex's
\* multi-agent v2 reports: it reads only collabAgentToolCall items, so it never sees an agent start.
ZeroOnSuccessNext ==
    \/ Send \/ ParentDone \/ Serve \/ Crash \/ Restart
    \/ \E a \in Agents : Start(a) \/ \E told \in BOOLEAN : Finish(a, told)
    \/ ReadWith(TRUE, TRUE) \/ FailWith(FALSE)
ZeroOnSuccessSpec == Init /\ [][ZeroOnSuccessNext]_vars /\ Fairness(TRUE, TRUE)
BlindSpec == Init /\ [][NextWith(FALSE, TRUE)]_vars /\ Fairness(FALSE, TRUE)
=============================================================================
