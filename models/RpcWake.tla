------------------------------- MODULE RpcWake -------------------------------
\* The wake (docs/driver-protocol.md, "Waking the AI"; docs/policy.md, "Nothing depends on remembering"): sub-agents an
\* rpc driver's harness runs outlive the AI's turn, and their results open a turn of their own. Nothing depends on the
\* AI or the person remembering to wait or check back.
\*
\* The driver (drivers/rpc/nexus_rpc/driver.py: serve, Turn.run, Turn.idle, Turn.release) is in one of four states:
\* no host ("none"), a turn open on a host ("turn": serve's active), a host kept after a turn with Turn.idle reading
\* it ("watch": serve's watch), and a host kept after it wrote a wake, read no further until the next send ("woke").
\* A turn that ends well while an agent runs, or with results the AI has not had, keeps the host (Turn.run's keep);
\* Turn.idle reads it, counting each agent's end and gathering its result, and writes one wake once the harness has
\* work for the AI (backends.codex_idle: none runs and there are results; muse_idle and grok_idle: the harness
\* begins a turn of its own, which may be while one still runs). A send on a kept host is the next turn on it
\* (Turn.renew): it gives the AI the results it holds, whether it opened for the wake or crossed it (codex_prompt
\* puts them ahead of the prompt; muse_prompt and acp_prompt take the harness's own turn). A host that runs nothing
\* and has no results is ended after IDLE_GRACE (Timeout). The person's stop of the last turn with no turn open ends
\* the kept host and every agent on it (serve, "stop"); so do the harness closing, and the driver's crash.
\*
\* The server (src/server/supervisor.cpp, Supervisor::receive's Wake and Supervisor::stop) opens a turn for a wake at
\* once, ahead of what waits, only with the driver up, no turn open and nothing waiting; any other wake crossed a send
\* on the way and is dropped, the turn that send opened carrying the results. Its stop with no turn open goes to the
\* driver only while it counts child agents. It writes one send per turn, after the open turn's done (rule 3).
\*
\* The lines go in order both ways (the pipes). The harness's notifications are read as they come (RpcChildAgents.tla
\* models that queue and the count's arithmetic; here the driver's count is its set of running agents).
\*
\* Assumptions, from the recorded harnesses (drivers/rpc/fixtures/*-subagent-*.json): Muse and Grok begin their own
\* turn within a second of the last result, well inside IDLE_GRACE, so Timeout is enabled only with no results held;
\* an agent that finishes while a turn is open has its result held for the AI (Codex's codex_prompt gathers it from
\* the agent's thread, as codex_idle does) until the AI takes it in that turn (Taken: a Codex wait_agent call, whose
\* collabAgentToolCall item names no agent, returns the final answers waiting in the parent's mailbox,
\* fixtures/codex-0.167.2-subagent-interrupt-wait.json) or a later turn gives it.
\*
\* `gave`, `cut` and `lost` are history: how many turns gave each agent's result, the agents a stop, an interrupt, a
\* harness failure or a crash ended (results and all), and those ended or dropped by anything else. `lost` must stay
\* empty.
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Agents, MaxPrompt, MaxStop

VARIABLES
    d,          \* the driver: "none", "turn", "watch" or "woke"
    up,         \* the driver process is alive
    run,        \* the agents running on the host (the driver counts them: backends' *Agents trackers)
    pend,       \* agents finished whose results the AI has not had (codex: Turn.results; muse, grok: the harness's)
    gave,       \* history: the turns that gave each agent's result to the AI
    cut,        \* history: agents a stop, the harness failing or a crash ended, with any result they held
    lost,       \* history: agents ended, or results dropped, by anything else
    spawned,    \* the agents started (each once: bounds the space)
    children,   \* the count the driver last wrote (Turn.children)
    dq,         \* the driver's lines to the server, in order
    sq,         \* the server's lines to the driver, in order
    sOpen,      \* the server has a turn open (Supervisor state_.openTurn != 0)
    sCount,     \* the server's count (Supervisor::childAgents_)
    prompts,    \* prompts the person typed (bounds the space)
    waiting,    \* the person's prompts waiting for a turn (Supervisor state_.waiting)
    stops       \* stops the person pressed (bounds the space)

vars == <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sq, sOpen, sCount, prompts, waiting, stops>>

Init ==
    /\ d = "none" /\ up = TRUE /\ run = {} /\ pend = {} /\ gave = [a \in Agents |-> 0] /\ cut = {} /\ lost = {}
    /\ spawned = {} /\ children = 0 /\ dq = <<>> /\ sq = <<>> /\ sOpen = FALSE /\ sCount = 0
    /\ prompts = 0 /\ waiting = 0 /\ stops = 0

Count(n) == [k |-> "count", n |-> n]
Done == [k |-> "done", n |-> 0]
WakeLine == [k |-> "wake", n |-> 0]
SendLine(w) == [k |-> "send", w |-> w]
StopLine == [k |-> "stop", w |-> FALSE]

\* The count's line, when its number changes (Turn.child_agents).
CountLines(n) == IF n = children THEN <<>> ELSE <<Count(n)>>

\* ---- The driver ----

\* The harness's host ends, and every agent on it: their running work and the results it held go to `into`.
Reaped(into) ==
    /\ into' = into \cup run \cup pend
    /\ run' = {} /\ pend' = {} /\ children' = 0 /\ d' = "none"

\* The parent spawns an agent in the turn.
Spawn(a) ==
    /\ up /\ d = "turn" /\ a \notin spawned
    /\ run' = run \cup {a} /\ spawned' = spawned \cup {a}
    /\ children' = Cardinality(run') /\ dq' = dq \o CountLines(Cardinality(run'))
    /\ UNCHANGED <<d, up, pend, gave, cut, lost, sq, sOpen, sCount, prompts, waiting, stops>>

\* An agent ends while the driver reads the host (in a turn, or Turn.idle); its result is held for the AI.
Finish(a) ==
    /\ up /\ d \in {"turn", "watch"} /\ a \in run
    /\ run' = run \ {a} /\ pend' = pend \cup {a}
    /\ children' = Cardinality(run') /\ dq' = dq \o CountLines(Cardinality(run'))
    /\ UNCHANGED <<d, up, gave, cut, lost, spawned, sq, sOpen, sCount, prompts, waiting, stops>>

\* An agent's work is stopped short (Codex's subAgentActivity interrupted, Muse's subagent/stop): it ends with no result.
Interrupted(a) ==
    /\ up /\ d \in {"turn", "watch"} /\ a \in run
    /\ run' = run \ {a} /\ cut' = cut \cup {a}
    /\ children' = Cardinality(run') /\ dq' = dq \o CountLines(Cardinality(run'))
    /\ UNCHANGED <<d, up, pend, gave, lost, spawned, sq, sOpen, sCount, prompts, waiting, stops>>

\* The AI takes the held results in its turn: Codex's wait_agent returns the agents' final answers waiting in the
\* parent's mailbox, and backends.codex_prompt drops what it gathered before the wait completed (every result held
\* in a turn was gathered in it: the turn's start gave the AI the rest). The turn gave them.
Taken ==
    /\ up /\ d = "turn" /\ pend # {}
    /\ pend' = {} /\ gave' = [a \in Agents |-> IF a \in pend THEN gave[a] + 1 ELSE gave[a]]
    /\ UNCHANGED <<d, up, run, cut, lost, spawned, children, dq, sq, sOpen, sCount, prompts, waiting, stops>>

\* What keeps the host when a turn ends well (Turn.run's keep). "fixed": an agent runs or results are held. "running":
\* only an agent running (the driver of #217, whose codex_prompt held no result of an agent that ended in the turn).
\* "reap": never (the driver before #214: every agent ended with the turn).
Keeps(mode) ==
    CASE mode = "fixed"   -> run # {} \/ pend # {}
      [] mode = "running" -> run # {}
      [] OTHER            -> FALSE

\* The turn ends well (the harness's turn completed).
TurnEndWith(mode) ==
    /\ up /\ d = "turn"
    /\ IF Keeps(mode)
       THEN d' = "watch" /\ dq' = Append(dq, Done) /\ UNCHANGED <<run, pend, children, lost>>
       ELSE Reaped(lost) /\ dq' = dq \o CountLines(0) \o <<Done>>
    /\ UNCHANGED <<up, gave, cut, spawned, sq, sOpen, sCount, prompts, waiting, stops>>

\* The turn ends badly: the harness failed or its stream closed. Turn.run reaps it.
TurnFail ==
    /\ up /\ d = "turn"
    /\ Reaped(cut) /\ dq' = dq \o CountLines(0) \o <<Done>>
    /\ UNCHANGED <<up, gave, lost, spawned, sq, sOpen, sCount, prompts, waiting, stops>>

\* Turn.idle returns the wake's prompt: the harness has work for the AI. serve writes the wake and reads no further.
Wake ==
    /\ up /\ d = "watch" /\ pend # {}
    /\ d' = "woke" /\ dq' = Append(dq, WakeLine)
    /\ UNCHANGED <<up, run, pend, gave, cut, lost, spawned, children, sq, sOpen, sCount, prompts, waiting, stops>>

\* Turn.idle's grace passes with nothing running and no results: Turn.release ends the host.
Timeout ==
    /\ up /\ d = "watch" /\ run = {} /\ pend = {}
    /\ d' = "none" /\ dq' = dq \o CountLines(0) /\ children' = 0
    /\ UNCHANGED <<up, run, pend, gave, cut, lost, spawned, sq, sOpen, sCount, prompts, waiting, stops>>

\* The kept host's harness closes on its own (Turn.idle's reader fails): Turn.release.
HostCloses ==
    /\ up /\ d = "watch"
    /\ Reaped(cut) /\ dq' = dq \o CountLines(0)
    /\ UNCHANGED <<up, gave, lost, spawned, sq, sOpen, sCount, prompts, waiting, stops>>

\* The driver reads the server's next line (serve). A send on a kept host renews the turn on it and gives the AI the
\* results it holds; on none it starts a host. A stop ends the open turn, or, with none open, the kept host.
DRead ==
    /\ up /\ sq # <<>>
    /\ sq' = Tail(sq)
    /\ LET m == Head(sq) IN
       IF m.k = "send" THEN
          /\ d # "turn"         \* serve refuses a send while a turn is open (OneTurn says it never comes)
          /\ d' = "turn"
          /\ gave' = [a \in Agents |-> IF a \in pend THEN gave[a] + 1 ELSE gave[a]]
          /\ pend' = {}
          /\ UNCHANGED <<run, cut, children, dq>>
       ELSE IF d = "none" THEN UNCHANGED <<d, run, pend, gave, cut, children, dq>>
       ELSE IF d = "turn" THEN Reaped(cut) /\ dq' = dq \o CountLines(0) \o <<Done>> /\ UNCHANGED gave
       ELSE Reaped(cut) /\ dq' = dq \o CountLines(0) /\ UNCHANGED gave
    /\ UNCHANGED <<up, lost, spawned, sOpen, sCount, prompts, waiting, stops>>

\* The driver dies anywhere; its host and agents end with it, and what was written to it is gone.
Crash ==
    /\ up
    /\ up' = FALSE /\ Reaped(cut) /\ sq' = <<>>
    /\ UNCHANGED <<gave, lost, spawned, dq, sOpen, sCount, prompts, waiting, stops>>

\* ---- The server and the person ----

Type ==
    /\ prompts < MaxPrompt /\ waiting = 0
    /\ prompts' = prompts + 1 /\ waiting' = 1
    /\ UNCHANGED <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sq, sOpen, sCount, stops>>

\* The server writes the waiting prompt to an idle driver (Supervisor::writeNext).
Write ==
    /\ up /\ ~sOpen /\ waiting = 1
    /\ sOpen' = TRUE /\ waiting' = 0 /\ sq' = Append(sq, SendLine(FALSE))
    /\ UNCHANGED <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sCount, prompts, stops>>

\* The person's stop: of the open turn, or, with none open, of the last while the driver counts child agents.
Stop ==
    /\ up /\ stops < MaxStop /\ (sOpen \/ sCount # 0)
    /\ stops' = stops + 1 /\ sq' = Append(sq, StopLine)
    /\ UNCHANGED <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sOpen, sCount, prompts, waiting>>

\* Whether the server opens a turn for a wake it reads. "idle": the driver up, no turn open and nothing waiting
\* (Supervisor::receive). "always": a server that opens one whatever is open. "never": an older server, which skips it.
Takes(mode) ==
    CASE mode = "idle"   -> up /\ ~sOpen /\ waiting = 0
      [] mode = "always" -> up
      [] OTHER           -> FALSE

\* The server reads the driver's next line; a wake it takes opens the next turn at once.
SReadWith(mode) ==
    /\ dq # <<>>
    /\ dq' = Tail(dq)
    /\ LET m == Head(dq) IN
       CASE m.k = "count" -> sCount' = m.n /\ UNCHANGED <<sOpen, sq>>
         [] m.k = "done"  -> sOpen' = FALSE /\ UNCHANGED <<sCount, sq>>
         [] OTHER         -> IF Takes(mode)
                             THEN sOpen' = TRUE /\ sq' = Append(sq, SendLine(TRUE)) /\ UNCHANGED sCount
                             ELSE UNCHANGED <<sOpen, sCount, sq>>
    /\ UNCHANGED <<d, up, run, pend, gave, cut, lost, spawned, children, prompts, waiting, stops>>

\* The server sees the driver's exit, once it has read what it wrote: the open turn is cut, the count reset, and the
\* driver started again.
Restart ==
    /\ ~up /\ dq = <<>>
    /\ up' = TRUE /\ sOpen' = FALSE /\ sCount' = 0 /\ sq' = <<>>
    /\ UNCHANGED <<d, run, pend, gave, cut, lost, spawned, children, dq, prompts, waiting, stops>>

NextWith(keep, take) ==
    \/ \E a \in Agents : Spawn(a) \/ Finish(a) \/ Interrupted(a)
    \/ Taken \/ TurnEndWith(keep) \/ TurnFail \/ Wake \/ Timeout \/ HostCloses \/ DRead \/ Crash
    \/ Type \/ Write \/ Stop \/ SReadWith(take) \/ Restart

FairWith(keep, take) ==
    /\ WF_vars(TurnEndWith(keep)) /\ WF_vars(Wake) /\ WF_vars(DRead) /\ WF_vars(SReadWith(take))
    /\ WF_vars(Write) /\ WF_vars(Restart) /\ WF_vars(Timeout)

Spec == Init /\ [][NextWith("fixed", "idle")]_vars /\ FairWith("fixed", "idle")
SafeSpec == Init /\ [][NextWith("fixed", "idle")]_vars

\* ---- Properties ----

TypeOK ==
    /\ d \in {"none", "turn", "watch", "woke"} /\ up \in BOOLEAN
    /\ run \subseteq Agents /\ pend \subseteq Agents /\ cut \subseteq Agents /\ lost \subseteq Agents
    /\ spawned \subseteq Agents /\ gave \in [Agents -> 0..2]
    /\ children \in 0..Cardinality(Agents) /\ sCount \in 0..Cardinality(Agents)
    /\ sOpen \in BOOLEAN /\ prompts \in 0..MaxPrompt /\ waiting \in 0..1 /\ stops \in 0..MaxStop

Sends(q) == {i \in DOMAIN q : q[i].k = "send"}
DriverOpen == IF up /\ d = "turn" THEN 1 ELSE 0

\* Never two turns open: the driver's open turn and the sends on their way to it number at most one, and the server
\* holds that one open. So no wake opens a turn while one is open.
OneTurn ==
    /\ DriverOpen + Cardinality(Sends(sq)) <= 1
    /\ (DriverOpen + Cardinality(Sends(sq)) = 1) => sOpen

\* Results are never lost: no agent ended, and no result dropped, but by a stop, an interrupt, the harness failing or
\* a crash.
ResultsKept == lost = {}

\* Each agent's result is given by at most one turn.
GivenOnce == \A a \in Agents : gave[a] <= 1

\* Every agent started is running, has its result held, was given by a turn, or was ended by a stop or a crash.
Accounted == \A a \in spawned : a \in run \/ a \in pend \/ gave[a] = 1 \/ a \in cut

\* The count is exact: the driver's is the agents running, and once its lines are read the server's is too; so the
\* server's count is above zero exactly while agents run.
CountExact ==
    /\ up => children = Cardinality(run)
    /\ (up /\ \A i \in DOMAIN dq : dq[i].k # "count") => (sCount > 0 <=> run # {})

\* A wake written holds results: the host it keeps reads no further until a send gives them, or a stop ends them.
WokeHolds == d = "woke" => pend # {}

\* Finished results eventually reach the AI in a turn, or were ended by a stop or a crash.
Woken == \A a \in Agents : (a \in pend) ~> (gave[a] >= 1 \/ a \in cut)

\* A kept host with nothing on it is ended.
IdleEnds == [](d = "watch" /\ run = {} /\ pend = {} => <>(d # "watch"))

\* Reversed witnesses (models/witnesses/WWake*.tla).
ReapAtEndSpec == Init /\ [][NextWith("reap", "idle")]_vars /\ FairWith("reap", "idle")
RunningOnlySpec == Init /\ [][NextWith("running", "idle")]_vars /\ FairWith("running", "idle")
NeverTakenSpec == Init /\ [][NextWith("fixed", "never")]_vars /\ FairWith("fixed", "never")
IntoTurnSpec == Init /\ [][NextWith("fixed", "always")]_vars /\ FairWith("fixed", "always")
=============================================================================
