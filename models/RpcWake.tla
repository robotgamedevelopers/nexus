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
\* driver only while it counts child agents. It writes one send per turn, after the open turn's done (rule 3). Friend
\* notes ready when a wake's turn opens ride on it (Supervisor::writeNext), and a wake's send takes no prompt, so that
\* send goes plain, and the driver gives it what the wake held before its prompt; the prompt is the notes alone. Each
\* send carries `r`, the agents whose results its prompt's own words give: none, for the server's sends. The server of
\* 2026-12-05 to 12-08 kept the wake's words before the notes, which named those results again (WWakeRepeated).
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
\* Grey (src/server/supervisor.cpp Supervisor::activity Idle; the window's grey cursor) must mean the AI is stopped and
\* waits for input: no turn open, no agent counted, nothing waiting, and nothing its harness does or will wake it with.
\* The driver says the last with its busy line (docs/driver-protocol.md, "busy"; driver.Turn.say_busy): true for as long
\* as it keeps a host between turns, written before the done of the turn that keeps it, false as the host ends.
\* GreyMeansStopped checks it; NoBusySpec, the driver before the busy line, shows the AI grey on a kept host holding a
\* result (Aurora's harness, Muse, between its sub-agent's result and its own turn: models/witnesses/WWakeGrey.tla).
\*
\* A turn the harness refuses alone, staying up (TurnRefused: a provider's refusal of a Codex turn), ends in its error
\* and keeps the host as a good end does; the error owes a recovery, which tells the AI to go on through the same driver
\* while it keeps a host, and ends the driver only when it keeps none (RecoverWith; Supervisor::recover). Neither ends
\* the AI's work (Stella, 2026-12-18).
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
    busy,       \* the driver's last busy line (Turn.busy)
    sBusy,      \* the server's (Supervisor::harnessBusy_)
    prompts,    \* prompts the person typed (bounds the space)
    waiting,    \* the person's prompts waiting for a turn (Supervisor state_.waiting)
    stops,      \* stops the person pressed (bounds the space)
    owe         \* the server owes a recovery for work: the last turn's done was an error's (Supervisor owed_, owedWork_)

vars == <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sq, sOpen, sCount, busy, sBusy, prompts, waiting,
          stops, owe>>

Init ==
    /\ d = "none" /\ up = TRUE /\ run = {} /\ pend = {} /\ gave = [a \in Agents |-> 0] /\ cut = {} /\ lost = {}
    /\ spawned = {} /\ children = 0 /\ dq = <<>> /\ sq = <<>> /\ sOpen = FALSE /\ sCount = 0
    /\ busy = FALSE /\ sBusy = FALSE
    /\ prompts = 0 /\ waiting = 0 /\ stops = 0 /\ owe = FALSE

Count(n) == [k |-> "count", n |-> n]
Done == [k |-> "done", n |-> 0]
ErrDone == [k |-> "done", n |-> 1]      \* the done of a turn that ended in its error (driver.Turn.run: error, then done)
WakeLine == [k |-> "wake", n |-> 0]
SendLine(w, r) == [k |-> "send", w |-> w, r |-> r]
StopLine == [k |-> "stop", w |-> FALSE]

\* The count's line, when its number changes (Turn.child_agents).
CountLines(n) == IF n = children THEN <<>> ELSE <<Count(n)>>

\* The busy line, when it changes (Turn.say_busy), by a driver that says it ("fixed"), or none ("never": before #232's
\* server half and this driver, the host's work went unsaid).
BusyLine(b) == [k |-> "busy", n |-> IF b THEN 1 ELSE 0]
BusyLines(say, b) == IF say = "never" \/ b = busy THEN <<>> ELSE <<BusyLine(b)>>
Busy(say, b) == busy' = (say # "never" /\ b)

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
    /\ UNCHANGED <<d, up, pend, gave, cut, lost, sq, sOpen, sCount, busy, sBusy, prompts, waiting, stops, owe>>

\* An agent ends while the driver reads the host (in a turn, or Turn.idle); its result is held for the AI.
Finish(a) ==
    /\ up /\ d \in {"turn", "watch"} /\ a \in run
    /\ run' = run \ {a} /\ pend' = pend \cup {a}
    /\ children' = Cardinality(run') /\ dq' = dq \o CountLines(Cardinality(run'))
    /\ UNCHANGED <<d, up, gave, cut, lost, spawned, sq, sOpen, sCount, busy, sBusy, prompts, waiting, stops, owe>>

\* An agent's work is stopped short (Codex's subAgentActivity interrupted, Muse's subagent/stop): it ends with no result.
Interrupted(a) ==
    /\ up /\ d \in {"turn", "watch"} /\ a \in run
    /\ run' = run \ {a} /\ cut' = cut \cup {a}
    /\ children' = Cardinality(run') /\ dq' = dq \o CountLines(Cardinality(run'))
    /\ UNCHANGED <<d, up, pend, gave, lost, spawned, sq, sOpen, sCount, busy, sBusy, prompts, waiting, stops, owe>>

\* The AI takes the held results in its turn: Codex's wait_agent returns the agents' final answers waiting in the
\* parent's mailbox, and backends.codex_prompt drops what it gathered before the wait completed (every result held
\* in a turn was gathered in it: the turn's start gave the AI the rest). The turn gave them.
Taken ==
    /\ up /\ d = "turn" /\ pend # {}
    /\ pend' = {} /\ gave' = [a \in Agents |-> IF a \in pend THEN gave[a] + 1 ELSE gave[a]]
    /\ UNCHANGED <<d, up, run, cut, lost, spawned, children, dq, sq, sOpen, sCount, busy, sBusy, prompts, waiting,
                   stops, owe>>

\* What keeps the host when a turn ends well (Turn.run's keep). "fixed": an agent runs or results are held. "running":
\* only an agent running (the driver of #217, whose codex_prompt held no result of an agent that ended in the turn).
\* "reap": never (the driver before #214: every agent ended with the turn).
Keeps(mode) ==
    CASE mode = "fixed"   -> run # {} \/ pend # {}
      [] mode = "running" -> run # {}
      [] OTHER            -> FALSE

\* The turn ends well (the harness's turn completed). A kept host is said busy before the done (Turn.run's finally),
\* so the server never reads the turn's end while the host goes unsaid; a reaped one, not busy.
TurnEndWith(mode, say) ==
    /\ up /\ d = "turn"
    /\ IF Keeps(mode)
       THEN /\ d' = "watch" /\ dq' = dq \o BusyLines(say, TRUE) \o <<Done>> /\ Busy(say, TRUE)
            /\ UNCHANGED <<run, pend, children, lost>>
       ELSE Reaped(lost) /\ dq' = dq \o CountLines(0) \o BusyLines(say, FALSE) \o <<Done>> /\ Busy(say, FALSE)
    /\ UNCHANGED <<up, gave, cut, spawned, sq, sOpen, sCount, sBusy, prompts, waiting, stops, owe>>

\* The turn ends badly: the harness failed or its stream closed. Turn.run reaps it, and the turn's error owes a
\* recovery.
TurnFail(say) ==
    /\ up /\ d = "turn"
    /\ Reaped(cut) /\ dq' = dq \o CountLines(0) \o BusyLines(say, FALSE) \o <<ErrDone>> /\ Busy(say, FALSE)
    /\ UNCHANGED <<up, gave, lost, spawned, sq, sOpen, sCount, sBusy, prompts, waiting, stops, owe>>

\* The harness refuses this one turn and stays up (Codex's turn/completed with status failed or interrupted: a
\* provider's refusal, such as OpenAI's cyber_policy; backends.codex_incomplete, Failure.turn_only). The turn ends in
\* its error (ErrDone, which owes a recovery), and the host is kept as at a good end (Keeps("fixed")): the agents
\* running on it and the results it holds are the AI's still, and the next turn runs on it. "keep": the driver since
\* 2026-12-18. "reap": the driver before, which reaped the host and everything on it at every failed turn (Stella,
\* 2026-12-18: ~60 sub-agents and background programs ended at each of 7 refusals; witness WWakeRefusalReaps).
TurnRefused(refuse, say) ==
    /\ up /\ d = "turn"
    /\ IF refuse = "keep" /\ Keeps("fixed")
       THEN /\ d' = "watch" /\ dq' = dq \o BusyLines(say, TRUE) \o <<ErrDone>> /\ Busy(say, TRUE)
            /\ UNCHANGED <<run, pend, children, lost>>
       ELSE Reaped(lost) /\ dq' = dq \o CountLines(0) \o BusyLines(say, FALSE) \o <<ErrDone>> /\ Busy(say, FALSE)
    /\ UNCHANGED <<up, gave, cut, spawned, sq, sOpen, sCount, sBusy, prompts, waiting, stops, owe>>

\* Turn.idle returns the wake's prompt: the harness has work for the AI. serve writes the wake and reads no further.
\* The host stays kept, and busy.
Wake ==
    /\ up /\ d = "watch" /\ pend # {}
    /\ d' = "woke" /\ dq' = Append(dq, WakeLine)
    /\ UNCHANGED <<up, run, pend, gave, cut, lost, spawned, children, sq, sOpen, sCount, busy, sBusy, prompts, waiting,
                   stops, owe>>

\* Turn.idle's grace passes with nothing running and no results: Turn.release ends the host.
Timeout(say) ==
    /\ up /\ d = "watch" /\ run = {} /\ pend = {}
    /\ d' = "none" /\ dq' = dq \o CountLines(0) \o BusyLines(say, FALSE) /\ children' = 0 /\ Busy(say, FALSE)
    /\ UNCHANGED <<up, run, pend, gave, cut, lost, spawned, sq, sOpen, sCount, sBusy, prompts, waiting, stops, owe>>

\* The kept host's harness closes on its own (Turn.idle's reader fails): Turn.release.
HostCloses(say) ==
    /\ up /\ d = "watch"
    /\ Reaped(cut) /\ dq' = dq \o CountLines(0) \o BusyLines(say, FALSE) /\ Busy(say, FALSE)
    /\ UNCHANGED <<up, gave, lost, spawned, sq, sOpen, sCount, sBusy, prompts, waiting, stops, owe>>

\* The driver reads the server's next line (serve). A send on a kept host renews the turn on it and gives the AI the
\* results it holds, and its prompt gives those its words name (r); on none it starts a host. A stop ends the open turn, or, with none open, the kept host.
DRead(say) ==
    /\ up /\ sq # <<>>
    /\ sq' = Tail(sq)
    /\ LET m == Head(sq) IN
       IF m.k = "send" THEN
          /\ d # "turn"         \* serve refuses a send while a turn is open (OneTurn says it never comes)
          /\ d' = "turn"
          /\ gave' = [a \in Agents |-> gave[a] + (IF a \in pend THEN 1 ELSE 0) + (IF a \in m.r THEN 1 ELSE 0)]
          /\ pend' = {}
          /\ UNCHANGED <<run, cut, children, dq, busy>>
       ELSE IF d = "none" THEN UNCHANGED <<d, run, pend, gave, cut, children, dq, busy>>
       ELSE IF d = "turn" THEN
          Reaped(cut) /\ dq' = dq \o CountLines(0) \o BusyLines(say, FALSE) \o <<Done>> /\ Busy(say, FALSE)
          /\ UNCHANGED gave
       ELSE Reaped(cut) /\ dq' = dq \o CountLines(0) \o BusyLines(say, FALSE) /\ Busy(say, FALSE) /\ UNCHANGED gave
    /\ UNCHANGED <<up, lost, spawned, sOpen, sCount, sBusy, prompts, waiting, stops, owe>>

\* The driver dies anywhere; its host and agents end with it, and what was written to it is gone.
Crash ==
    /\ up
    /\ up' = FALSE /\ Reaped(cut) /\ sq' = <<>> /\ busy' = FALSE
    /\ UNCHANGED <<gave, lost, spawned, dq, sOpen, sCount, sBusy, prompts, waiting, stops, owe>>

\* ---- The server and the person ----

Type ==
    /\ prompts < MaxPrompt /\ waiting = 0
    /\ prompts' = prompts + 1 /\ waiting' = 1
    /\ UNCHANGED <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sq, sOpen, sCount, busy, sBusy, stops, owe>>

\* The server writes the waiting prompt to an idle driver (Supervisor::writeNext).
Write ==
    /\ up /\ ~sOpen /\ waiting = 1
    /\ sOpen' = TRUE /\ waiting' = 0 /\ sq' = Append(sq, SendLine(FALSE, {}))
    /\ owe' = FALSE         \* a turn that opens settles what is owed (Supervisor::writeNext)
    /\ UNCHANGED <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sCount, busy, sBusy, prompts, stops>>

\* The person's stop: of the open turn, or, with none open, of the last while the driver counts child agents or says
\* busy.
Stop ==
    /\ up /\ stops < MaxStop /\ (sOpen \/ sCount # 0 \/ sBusy)
    /\ stops' = stops + 1 /\ sq' = Append(sq, StopLine)
    /\ UNCHANGED <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sOpen, sCount, busy, sBusy, prompts,
                   waiting, owe>>

\* Whether the server opens a turn for a wake it reads. "idle": the driver up, no turn open and nothing waiting
\* (Supervisor::receive). "always": a server that opens one whatever is open. "never": an older server, which skips it.
Takes(mode) ==
    CASE mode = "idle"   -> up /\ ~sOpen /\ waiting = 0
      [] mode = "always" -> up
      [] OTHER           -> FALSE

\* What the prompt of a wake's turn that carries notes says of the results. "fixed": nothing, the notes alone.
\* "repeat": the wake's own words before the notes, naming the results the wake held (pend, unchanged while the driver
\* is woke: the server of 2026-12-05 to 12-08).
Words(words) == IF words = "repeat" THEN pend ELSE {}

\* The server reads the driver's next line; a wake it takes opens the next turn at once, a wake's send, or, with friend
\* notes ready (notes), a plain one.
SReadNotes(mode, words, notes) ==
    /\ dq # <<>>
    /\ dq' = Tail(dq)
    /\ LET m == Head(dq) IN
       CASE m.k = "count" -> sCount' = m.n /\ UNCHANGED <<sOpen, sq, sBusy, owe>>
         [] m.k = "busy"  -> sBusy' = (m.n = 1) /\ UNCHANGED <<sOpen, sCount, sq, owe>>
         \* An error's done owes a recovery for the work (Supervisor::close, owe).
         [] m.k = "done"  -> sOpen' = FALSE /\ owe' = (m.n = 1) /\ UNCHANGED <<sCount, sq, sBusy>>
         [] OTHER         -> IF Takes(mode)
                             THEN /\ sOpen' = TRUE /\ owe' = FALSE /\ UNCHANGED <<sCount, sBusy>>
                                  /\ sq' = Append(sq, IF notes THEN SendLine(FALSE, Words(words))
                                                            ELSE SendLine(TRUE, {}))
                             ELSE UNCHANGED <<sOpen, sCount, sq, sBusy, owe>>
    /\ UNCHANGED <<d, up, run, pend, gave, cut, lost, spawned, children, busy, prompts, waiting, stops>>

SReadAll(mode, words) == \E notes \in BOOLEAN : SReadNotes(mode, words, notes)

SReadWith(mode) == SReadAll(mode, "fixed")

\* The recovery owed, at its time (Supervisor::recover), with the driver up and no turn open: the AI is told to go on
\* (the server's prompt waits, first). "keep": a driver that keeps its harness's host (the server counts its agents or
\* reads it busy) is kept, and the prompt is written to it (Write); one that keeps nothing is ended, so that a fresh
\* one resumes the harness session. "end": the server before 2026-12-18, which ended the idle driver whatever it kept,
\* and every agent on its host with it (witness WWakeRecoverEnds). Ending the driver is never a stop or a crash: what
\* it ends is lost.
RecoverWith(mode) ==
    /\ owe /\ up /\ ~sOpen
    /\ owe' = FALSE /\ waiting' = 1
    /\ IF mode = "keep" /\ (sCount # 0 \/ sBusy)
       THEN UNCHANGED <<d, up, run, pend, lost, children, sq, busy>>
       ELSE up' = FALSE /\ Reaped(lost) /\ sq' = <<>> /\ busy' = FALSE
    /\ UNCHANGED <<gave, cut, spawned, dq, sOpen, sCount, sBusy, prompts, stops>>

\* The server sees the driver's exit, once it has read what it wrote: the open turn is cut, the count reset, and the
\* driver started again.
Restart ==
    /\ ~up /\ dq = <<>>
    /\ up' = TRUE /\ sOpen' = FALSE /\ sCount' = 0 /\ sBusy' = FALSE /\ sq' = <<>>
    /\ UNCHANGED <<d, run, pend, gave, cut, lost, spawned, children, dq, busy, prompts, waiting, stops, owe>>

NextRefusing(keep, take, say, words, refuse, recover) ==
    \/ \E a \in Agents : Spawn(a) \/ Finish(a) \/ Interrupted(a)
    \/ Taken \/ TurnEndWith(keep, say) \/ TurnFail(say) \/ TurnRefused(refuse, say) \/ Wake \/ Timeout(say)
    \/ HostCloses(say) \/ DRead(say)
    \/ Crash \/ Type \/ Write \/ Stop \/ SReadAll(take, words) \/ RecoverWith(recover) \/ Restart

NextFull(keep, take, say, words) == NextRefusing(keep, take, say, words, "keep", "keep")

NextAll(keep, take, say) == NextFull(keep, take, say, "fixed")

FairAll(keep, take, say) ==
    /\ WF_vars(TurnEndWith(keep, say)) /\ WF_vars(Wake) /\ WF_vars(DRead(say)) /\ WF_vars(SReadWith(take))
    /\ WF_vars(Write) /\ WF_vars(Restart) /\ WF_vars(Timeout(say)) /\ WF_vars(RecoverWith("keep"))

NextWith(keep, take) == NextAll(keep, take, "fixed")
FairWith(keep, take) == FairAll(keep, take, "fixed")

Spec == Init /\ [][NextWith("fixed", "idle")]_vars /\ FairWith("fixed", "idle")
SafeSpec == Init /\ [][NextWith("fixed", "idle")]_vars

\* ---- Properties ----

TypeOK ==
    /\ d \in {"none", "turn", "watch", "woke"} /\ up \in BOOLEAN
    /\ run \subseteq Agents /\ pend \subseteq Agents /\ cut \subseteq Agents /\ lost \subseteq Agents
    /\ spawned \subseteq Agents /\ gave \in [Agents -> 0..2]
    /\ children \in 0..Cardinality(Agents) /\ sCount \in 0..Cardinality(Agents)
    /\ sOpen \in BOOLEAN /\ prompts \in 0..MaxPrompt /\ waiting \in 0..1 /\ stops \in 0..MaxStop
    /\ busy \in BOOLEAN /\ sBusy \in BOOLEAN /\ owe \in BOOLEAN

Sends(q) == {j \in DOMAIN q : q[j].k = "send"}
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
    /\ (up /\ \A j \in DOMAIN dq : dq[j].k # "count") => (sCount > 0 <=> run # {})

\* A wake written holds results: the host it keeps reads no further until a send gives them, or a stop ends them.
WokeHolds == d = "woke" => pend # {}

\* Finished results eventually reach the AI in a turn, or were ended by a stop or a crash.
Woken == \A a \in Agents : (a \in pend) ~> (gave[a] >= 1 \/ a \in cut)

\* Grey, as the server shows it (Supervisor::activity Idle): no turn open, no agent counted, not busy, nothing waiting.
Grey == ~sOpen /\ sCount = 0 /\ ~sBusy /\ waiting = 0

\* Grey means the AI is stopped and waits for input: its driver keeps no host, so nothing runs and no result waits to
\* wake it (Glenn, 2026-11-30: "I can trust the grey prompt literally means 'This AI is stopped and waiting for input'").
GreyMeansStopped == Grey => (d = "none" /\ run = {} /\ pend = {})

\* The driver's busy is the kept host: said true exactly while it keeps one, and the server's agrees once read.
BusyExact ==
    /\ up => ((d \in {"watch", "woke"} => busy) /\ (d = "none" => ~busy))
    /\ (up /\ \A j \in DOMAIN dq : dq[j].k # "busy") => (sBusy <=> busy)

\* A kept host with nothing on it is ended.
IdleEnds == [](d = "watch" /\ run = {} /\ pend = {} => <>(d # "watch"))

\* Reversed witnesses (models/witnesses/WWake*.tla).
ReapAtEndSpec == Init /\ [][NextWith("reap", "idle")]_vars /\ FairWith("reap", "idle")
RunningOnlySpec == Init /\ [][NextWith("running", "idle")]_vars /\ FairWith("running", "idle")
NeverTakenSpec == Init /\ [][NextWith("fixed", "never")]_vars /\ FairWith("fixed", "never")
IntoTurnSpec == Init /\ [][NextWith("fixed", "always")]_vars /\ FairWith("fixed", "always")
\* The driver before the busy line: a kept host goes unsaid, and the AI shows grey while it runs (GreyMeansStopped).
NoBusySpec == Init /\ [][NextAll("fixed", "idle", "never")]_vars /\ FairAll("fixed", "idle", "never")
\* The server of 2026-12-05 to 12-08: a wake's turn with friend notes kept the wake's words before them, so the AI was
\* given each result twice, by the driver and by the prompt (GivenOnce).
RepeatedSpec == Init /\ [][NextFull("fixed", "idle", "fixed", "repeat")]_vars
\* The driver before 2026-12-18: a turn the harness refused alone reaped its host, and the agents running on it
\* (ResultsKept).
RefusalReapsSpec == Init /\ [][NextRefusing("fixed", "idle", "fixed", "fixed", "reap", "keep")]_vars
\* The server before 2026-12-18: the recovery of a refused turn ended the idle driver that kept the host, and the agents
\* running on it (ResultsKept).
RecoverEndsSpec == Init /\ [][NextRefusing("fixed", "idle", "fixed", "fixed", "keep", "end")]_vars
=============================================================================
