---------------------------- MODULE RpcChildAgents ----------------------------
\* The child agents an rpc driver (drivers/rpc) counts, and the count nexus-server holds for them
\* (docs/driver-protocol.md, child-agents; Supervisor::childAgents_). The server shows one cell per active agent (the
\* AI in its turn and each child), and its drain counts a session with an open turn, a count above zero or a busy
\* harness as working (Supervisor::holdsWork, docs/builds.md Handover step 3).
\*
\* The harness (Codex's app server, Grok, Muse, Antigravity) runs on a host the driver starts for a turn. A spawned
\* agent starts once and may be given work again after its work ends. The harness reports each start and each new
\* piece of work on the spawning session (Codex: a subAgentActivity item, kind started or interacted) before the
\* agent's work could be reported done; the report of an agent's end may never come. The harness's notifications reach
\* the driver in order, and the driver's lines reach the server in order (the pipes). The driver can crash at any
\* point; the harness and its agents end with it (its stdin closes), and the server resets the count and busy when it
\* sees the driver exit, then starts it again.
\*
\* How a turn ends (Turn.run's finally): a turn that fails, or is stopped, reaps the host, and every agent it spawned
\* ends with it: the driver writes zero, then done. A turn that ends well reaps it too, unless the harness is one whose
\* host outlives a turn while its sub-agents run (Keeps: Codex, Grok and Muse, backends.IDLE; Antigravity never), or
\* one whose host is parked (Parks, below), and
\* the driver counts an agent, or holds results for the AI (Codex's Turn.results, not modelled here: a keep with a
\* count of zero is allowed): then it keeps the host (docs/driver-protocol.md, "Waking the AI"; models/RpcWake.tla
\* owns the wake itself). It writes busy before the done of the turn that keeps it, the count stays, and the driver
\* reads the kept host (Turn.idle), counting each end, until the next turn runs on it or it ends (Release: the
\* person's stop with no turn open, the harness closing, or the grace passing): zero, then busy false. The next turn
\* on a kept host keeps its agents, its notifications not yet read, and the driver's count.
\*
\* Parks (driver.PARKS: Antigravity). Antigravity 1.5.20 tells the AI, on the first prompt after it loads a
\* conversation into a new process, that its sub-agents and background tasks were stopped by a server restart, however
\* the last process ended (its cortex processLoadedTrajectory and executeOne; docs/driver-protocol.md, "Antigravity's
\* parked host"). So a turn of a harness that parks, ending well, parks its host instead of
\* reaping it: the host stays, the count goes to zero and the tracker starts afresh (agy keeps its prompt open while
\* a sub-agent has work, so at its end none has: ParentDone, and Start after it, are so constrained), nothing is said
\* busy, and the next turn runs on it. A parked host is read
\* (Turn.parked_idle) and ended the moment it does work of its own or closes (Release), so nothing runs on it while the
\* AI shows stopped (ParkedQuiet). falseRestart is history: a parking harness's host ended at a turn that ended well
\* with nothing on it, which the harness takes for a restart that never happened (NoFalseRestart; the driver before
\* this, ParkReapSpec, did it every turn, and #554's clean exit changed only how it ended, which agy does not look at).
\*
\* A parked host still ends at a stop, a failure, its own work or its closing, and the next turn then loads the
\* conversation into a new process, which agy tells the AI was a server restart. fresh is the driver having run no
\* host since it started: its first host follows a real restart (the server's, or this AI's driver's: Restart), and
\* agy's notice is true then. Any later new host of a harness that parks owes the AI a note with its prompt saying
\* there was no restart and what ended the old host (NoteOwed; backends.reload_note, Turn.host_ended); the driver
\* adds it exactly then (Send). falseNotice is history: a new host's notice of a restart that never happened, with no
\* note (NoFalseNotice; NoNoteSpec is the driver without the note, which it rejects).
\*
\* Grok reports its sub-agents the same way (subagent_spawned, then subagent_finished, which may never come, on the
\* parent's session; backends.GrokAgents), Muse too: a subagent item on the root session whose controlStatus goes
\* accepted or running (a start, or new work given by subagent_send_message), then resultReady or closed, or a
\* sub-agent tool call naming it that Muse answers target_missing (it no longer knows the child), which may never come
\* (backends.MuseAgents). Antigravity reports sub-agents via invoke_subagent (binding conversationId),
\* send_message (re-waking an idle sub-agent), and manage_subagents (kill, kill_all, and list reconciling active vs idle
\* sub-agents; backends.AntigravityAgents), while an un-queried idle transition goes unreported until the turn ends.
\*
\* Stalled (Emma, 2026-12-08: an Antigravity child revived after a 401 sat "running, thinking" with its lastStepTime
\* frozen 17 minutes and counted as a live pip until killed by hand). agy can report a sub-agent running while it does
\* nothing, and reports no end of one, so on a harness that parks (Antigravity) the driver's timer marks stalled a
\* known agent that showed no step for server_limits child_stall_ms (Stall; AntigravityAgents.check_stalls, from
\* Turn._stall_check), and looks at a stalled one again (Revive: its transcript grew). A stalled agent stays known and
\* is never ended; the count the driver writes leaves it out (CountIsLive), so it is no pip. A step the harness reports
\* of it (its own tool call, kind "step", or new work, a "start") brings it back. Which agents stall is the timer's
\* (time is not modelled), so on a harness that parks any known agent may.
\*
\* Muse's spawn calls (Calls not empty; Aurora, 2026-12-21: after Muse resumed her session from an older checkpoint,
\* each spawn whose reused id collided with an owner it still held failed with "owner attempt predecessor conflicts
\* with the durable admission" and left its subagent item accepted, with no update and no end: a running pip for
\* ever). Muse reports a child's item admitted before it starts (a "wait" where every other report is a "start": its
\* controlStatus accepted), and the driver keeps which known agents still wait (waiting). Off a harness that parks
\* only a waiting agent is ever shown stalled (StalledWaits): by the driver's timer (Stall, MuseAgents.check_stalls),
\* or at once by the failure of the spawn call that made it.
\*
\* The AI's spawn call is an item of its own on the session (a toolCall, subagent_spawn). Muse reports its start, with
\* its task name (CallStart: a "call"); the item of the child it makes, under main/<task name>/ (StartAs with the
\* call: a report that carries the task name, once, while the call is open or, as feared and never recorded, after its
\* answer and before the turn's done: "late"); and its answer, that it succeeded or failed (CallEnd: "callok",
\* "callfail"). Nothing in Muse's stream ties a call to its child's item but the task name and the order, so the driver
\* keeps each open call with the items of its task name first reported while it was open (spawns), and a call that
\* fails stalls the one such item, when it still waits (ReadCall). Two calls of one task name could each take the
\* other's child for its own, so a call is tied, and its failure stalls nothing, when another call of its task name
\* started earlier in the turn, open still or answered (tied, named); the timer stands for a tied call's child. The
\* turn's end drops every open call and name. maker is the harness's truth, the call that made each agent, and blamed
\* the history of which call's failure stalled it: OwnChildOnly says a failed call stalls only the agent it made. Ties
\* is the rule: "turn", this driver's; "open", the driver that tied only calls open at once (WRpcSpawnForgot: call A
\* answered, its child's item late inside call B of the same name, which fails having made none, and A's healthy child
\* is stalled); "none", the driver before that (WRpcSpawnUntied: a refused call stalls the healthy child of the
\* admitted call beside it).
\*
\* An item that still waits, reported again as it was (Muse sends an item again unchanged:
\* fixtures/muse-1.4.25-subagent-wait.json, messages 10 and 11), is no step: a stalled one stays stalled (ReadAgent).
\* Not modelled, and held by the unit tests (test_driver.MuseStalledSpawn): Muse's two waiting statuses (accepted,
\* starting) are one here; a task name the driver cannot use (none, or one holding "/"), whose call ties and stalls
\* nothing; an item/started sent twice (the driver takes an item into a call's window only when it first sees it).
\*
\* backends.CodexAgents (and the others) is the driver's set (known), Turn.child_agents its report (written when the
\* number changes), Turn.reaped its zero after the harness is reaped, written before the turn's done, and Turn.say_busy
\* the busy line. backends.MuseAgents' waiting, spawns, tied and named are the variables of those names. Bound to the
\* code by drivers/rpc/child_agents_walk.py (RpcChildAgentsTrace.tla).
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Agents, MaxTurn, MaxWork, Keeps, Parks,
          Calls,      \* the ids of the AI's spawn calls a host may see (Muse); empty for a harness that reports none
          Tasks,      \* the task names a spawn call may give
          Ties        \* which spawn calls are tied: "turn" (this driver), "open" or "none" (the drivers before it)

VARIABLES
    turns,      \* turns sent so far
    work,       \* times an agent was given work this turn (bounds the state space)
    open,       \* the driver has a turn open (Turn.run runs)
    host,       \* the harness's process runs: in a turn, or kept after one (Turn.host)
    running,    \* the agents with work running in the harness
    spawned,    \* the agents spawned this turn
    hq,         \* the harness's notifications to the driver, in order
    known,      \* the driver's running agents (backends.CodexAgents.running)
    reported,   \* the count the driver last wrote (Turn.children)
    busy,       \* the driver's last busy line (Turn.busy)
    dq,         \* the driver's lines to the server, in order
    sOpen,      \* the server's open turn (Supervisor state_.openTurn != 0)
    sCount,     \* the server's count (Supervisor::childAgents_)
    sBusy,      \* the server's busy (Supervisor::harnessBusy_)
    up,         \* the driver process is alive
    falseRestart, \* history: a parking harness's host ended at a turn that ended well with nothing on it
    fresh,      \* the driver has started no host since it started (its first follows a real restart)
    falseNotice, \* history: a new host told the AI of a restart that never happened, with no note from the driver
    toldEnded,  \* agents whose end was reported on this host and not started again (killed or listed idle/gone)
    stalled,    \* the driver's known agents it shows stalled (AntigravityAgents.stalled, MuseAgents.stalled): no pip
    waiting,    \* the driver's known agents whose item still reads admitted and not started (MuseAgents.waiting)
    maker,      \* the harness's truth: the spawn call that made each agent on this host (NoCall, NoRoot or a call)
    calls,      \* the harness's spawn calls on this host: each one's state and, while it matters, its task name
    spawns,     \* the driver's open spawn calls, each with its task name and items (MuseAgents.spawns)
    tied,       \* the driver's open spawn calls whose failure stalls nothing (MuseAgents.tied)
    named,      \* the task names of this turn's spawn calls, open or answered (MuseAgents.named)
    blamed      \* history: the failed spawn call whose failure stalled each agent on this host (NoCall: none)

\* What a harness with spawn calls adds, and what the driver keeps of them.
callVars == <<waiting, maker, calls, spawns, tied, named, blamed>>

vars == <<turns, work, open, host, running, spawned, hq, known, reported, busy, dq, sOpen, sCount, sBusy, up,
          falseRestart, fresh, falseNotice, toldEnded, stalled, waiting, maker, calls, spawns, tied, named, blamed>>

\* maker: an agent not started on this host, and one started by no spawn call of the AI's (a sub-agent's own child).
NoCall == ""
NoRoot == "-"
\* A spawn call not yet made on this host, and one that is over: answered and its child's item reported, or its turn
\* done. Between them it is "open" (its task name kept), then "late" (answered, its child's item still to come).
NewCall == [state |-> "new", task |-> ""]
OverCall == [state |-> "over", task |-> ""]

Init ==
    /\ turns = 0 /\ work = 0 /\ open = FALSE /\ host = FALSE /\ running = {} /\ spawned = {} /\ hq = <<>>
    /\ known = {} /\ reported = 0 /\ busy = FALSE /\ dq = <<>> /\ sOpen = FALSE /\ sCount = 0 /\ sBusy = FALSE
    /\ up = TRUE /\ falseRestart = FALSE /\ fresh = TRUE /\ falseNotice = FALSE /\ toldEnded = {}
    /\ stalled = {} /\ waiting = {} /\ maker = [a \in Agents |-> NoCall] /\ calls = [c \in Calls |-> NewCall]
    /\ spawns = {} /\ tied = {} /\ named = {} /\ blamed = [a \in Agents |-> NoCall]

CountLine(n) == [kind |-> "count", n |-> n]
BusyLine(b) == [kind |-> "busy", n |-> IF b THEN 1 ELSE 0]
DoneLine == [kind |-> "done", n |-> 0]
\* A notification of the harness: its kind, the agent (or the spawn call) it is of, and the task name it carries (a
\* spawn call's start, and the first report of the item a spawn call made; "" for every other).
Msg(kind, who, task) == [kind |-> kind, agent |-> who, task |-> task]
Done == Msg("done", "", "")

\* The driver writes the count when its number changes.
Report(n) ==
    IF n = reported THEN UNCHANGED <<reported, dq>> ELSE reported' = n /\ dq' = Append(dq, CountLine(n))

\* The busy line, when it changes (Turn.say_busy).
BusyLines(b) == IF b = busy THEN <<>> ELSE <<BusyLine(b)>>

\* A new host of a harness that parks loads a conversation with a step into a new process, which it tells the AI was a
\* server restart; with no restart since the last host of this driver ended, the driver owes the AI a note.
NoteOwed == Parks /\ ~host /\ turns > 0 /\ ~fresh

\* The server sends a prompt; the driver starts the harness for it, or runs the turn on the host it kept (Turn.renew).
\* noted: the driver's prompt to a new host carries the note (backends.reload_note).
SendWith(noted) ==
    /\ up /\ ~sOpen /\ ~open /\ dq = <<>> /\ turns < MaxTurn
    /\ turns' = turns + 1 /\ work' = 0 /\ open' = TRUE /\ host' = TRUE /\ sOpen' = TRUE /\ spawned' = {}
    /\ fresh' = FALSE /\ falseNotice' = (falseNotice \/ (NoteOwed /\ ~noted))
    /\ UNCHANGED <<running, hq, known, reported, busy, dq, sCount, sBusy, up, falseRestart, toldEnded, stalled>>
    /\ UNCHANGED callVars

\* This driver notes exactly when the note is owed.
Send == SendWith(NoteOwed)

\* The parent spawns an agent, or gives one whose work ended more work; the harness reports it on the parent's session.
\* c is the AI's spawn call that made it (Muse: this is its item's first report, under main/<the call's task name>/,
\* while the call is open or late; a call makes one agent, and its agent is new to the host), or NoCall: more work for
\* one that ran, its item sent again, or a sub-agent's own child, none of which carries a call's task name. w: its
\* item reads admitted and not started (Muse's accepted), where every other harness reports an agent only once it runs.
StartAs(a, c, w) ==
    /\ open /\ a \notin running /\ work < MaxWork
    /\ Parks => \A i \in DOMAIN hq : hq[i].kind # "done"
    /\ w => Calls # {}
    /\ IF c = NoCall
       THEN /\ maker' = IF Calls = {} \/ maker[a] # NoCall THEN maker ELSE [maker EXCEPT ![a] = NoRoot]
            /\ UNCHANGED calls
       ELSE /\ c \in Calls /\ calls[c].state \in {"open", "late"}
            /\ maker[a] = NoCall /\ \A b \in Agents : maker[b] # c
            /\ maker' = [maker EXCEPT ![a] = c]
            /\ calls' = IF calls[c].state = "late" THEN [calls EXCEPT ![c] = OverCall] ELSE calls
    /\ running' = running \cup {a} /\ spawned' = spawned \cup {a} /\ work' = work + 1
    /\ toldEnded' = toldEnded \ {a}
    /\ hq' = Append(hq, Msg(IF w THEN "wait" ELSE "start", a, IF c = NoCall THEN "" ELSE calls[c].task))
    /\ UNCHANGED <<turns, open, host, known, reported, busy, dq, sOpen, sCount, sBusy, up, falseRestart, fresh,
                   falseNotice, stalled, waiting, spawns, tied, named, blamed>>

\* A start as every harness but Muse reports it.
Start(a) == StartAs(a, NoCall, FALSE)

\* The AI calls Muse's subagent_spawn with task name t, in its turn; Muse reports the call's item started.
CallStart(c, t) ==
    /\ open /\ c \in Calls /\ t \in Tasks /\ calls[c].state = "new"
    /\ \A i \in DOMAIN hq : hq[i].kind # "done"
    /\ calls' = [calls EXCEPT ![c] = [state |-> "open", task |-> t]]
    /\ hq' = Append(hq, Msg("call", c, t))
    /\ UNCHANGED <<turns, work, open, host, running, spawned, known, reported, busy, dq, sOpen, sCount, sBusy, up,
                   falseRestart, fresh, falseNotice, toldEnded, stalled, waiting, maker, spawns, tied, named, blamed>>

\* Muse answers an open spawn call: it succeeded (ok), or it failed (refused with no agent made, or admitted and never
\* started: the agent it made is left waiting, and its work ends with no word, Finish). An open call is one of a turn
\* whose done is not yet written (ParentDone).
CallEnd(c, ok) ==
    /\ c \in Calls /\ calls[c].state = "open"
    /\ calls' = [calls EXCEPT ![c] = IF (\E a \in Agents : maker[a] = c) THEN OverCall
                                     ELSE [state |-> "late", task |-> calls[c].task]]
    /\ hq' = Append(hq, Msg(IF ok THEN "callok" ELSE "callfail", c, ""))
    /\ UNCHANGED <<turns, work, open, host, running, spawned, known, reported, busy, dq, sOpen, sCount, sBusy, up,
                   falseRestart, fresh, falseNotice, toldEnded, stalled, waiting, maker, spawns, tied, named, blamed>>

\* An agent with work takes a step of its own (a tool call of its), which the harness reports on the parent's session.
Step(a) ==
    /\ open /\ Parks /\ a \in running /\ work < MaxWork
    /\ work' = work + 1
    /\ hq' = Append(hq, Msg("step", a, ""))
    /\ UNCHANGED <<turns, open, host, running, spawned, known, reported, busy, dq, sOpen, sCount, sBusy, up,
                   falseRestart, fresh, falseNotice, toldEnded, stalled>>
    /\ UNCHANGED callVars

\* An agent's work ends, in a turn or on a kept host; the harness may report it (completed, interrupted, its thread's
\* turn/completed, or Antigravity manage_subagents kill/list) or not.
Finish(a, told) ==
    /\ host /\ a \in running
    /\ running' = running \ {a}
    /\ toldEnded' = IF told THEN toldEnded \cup {a} ELSE toldEnded
    /\ hq' = IF told THEN Append(hq, Msg("end", a, "")) ELSE hq
    /\ UNCHANGED <<turns, work, open, host, spawned, known, reported, busy, dq, sOpen, sCount, sBusy, up,
                   falseRestart, fresh, falseNotice, stalled>>
    /\ UNCHANGED callVars

\* The parent's turn completes (whatever its status), with agents still running or not; on a harness that parks, with
\* none running (agy keeps its prompt open while a sub-agent has work: fixtures/antigravity-1.5.16-subagent-spawn.json).
\* Its spawn calls are over with it: one still open gets no answer, and the item of one answered was reported by now
\* (in Muse's recorded spawn the item comes before the call's answer: fixtures/muse-1.4.25-subagent-wait.json).
ParentDone ==
    /\ open /\ \A i \in DOMAIN hq : hq[i].kind # "done"
    /\ Parks => running = {}
    /\ hq' = Append(hq, Done)
    /\ calls' = [c \in Calls |-> IF calls[c].state \in {"open", "late"} THEN OverCall ELSE calls[c]]
    /\ UNCHANGED <<turns, work, open, host, running, spawned, known, reported, busy, dq, sOpen, sCount, sBusy, up,
                   falseRestart, fresh, falseNotice, toldEnded, stalled, waiting, maker, spawns, tied, named, blamed>>

\* Whether a turn that ends well may keep its host (Turn.run's keep): only a harness that keeps one, and then always
\* while the driver counts an agent; with none counted, only for results it holds (Codex), which this model leaves open.
KeepChoices == IF ~Keeps THEN {FALSE} ELSE IF reported > 0 THEN {TRUE} ELSE BOOLEAN

\* A host's end takes its spawn calls and agents with it, and the driver's tracker (a new host has a new one).
CallsReset ==
    /\ waiting' = {} /\ maker' = [a \in Agents |-> NoCall] /\ calls' = [c \in Calls |-> NewCall]
    /\ spawns' = {} /\ tied' = {} /\ named' = {} /\ blamed' = [a \in Agents |-> NoCall]

\* The host is reaped, and every agent with it: the driver writes zero (unless `zero` is false: the fault), then busy
\* false, then `last` (the turn's done, or nothing for a kept host's end).
ReapWith(zero, last) ==
    /\ host' = FALSE /\ running' = {} /\ hq' = <<>> /\ known' = {} /\ busy' = FALSE /\ toldEnded' = {}
    /\ stalled' = {} /\ CallsReset
    /\ IF zero /\ reported # 0
       THEN reported' = 0 /\ dq' = dq \o <<CountLine(0)>> \o BusyLines(FALSE) \o last
       ELSE UNCHANGED reported /\ dq' = dq \o BusyLines(FALSE) \o last

\* The zero a park writes, when the count is not zero already.
CountLines0 == IF reported # 0 THEN <<CountLine(0)>> ELSE <<>>

\* How the driver ends a turn: it keeps the host (busy, then done; the count stays), parks it (a harness that parks:
\* zero, then done; never busy), or reaps it (zero, busy false, done). park: "fixed", this driver; "reap", the driver
\* before it, which reaped a parking harness's host too; "stale", a park that leaves the count as it was. A turn's end
\* drops every spawn call the driver holds open, and the turn's task names (MuseAgents._spawned, turn/completed).
EndWith(zero, keep, park) ==
    /\ open' = FALSE
    /\ IF keep
       THEN /\ hq' = Tail(hq) /\ busy' = TRUE /\ dq' = dq \o BusyLines(TRUE) \o <<DoneLine>>
            /\ spawns' = {} /\ tied' = {} /\ named' = {}
            /\ UNCHANGED <<host, running, known, reported, falseRestart, fresh, falseNotice, toldEnded, stalled,
                           waiting, maker, calls, blamed>>
       ELSE IF Parks /\ park # "reap"
       THEN /\ hq' = Tail(hq) /\ UNCHANGED <<host, running, busy, falseRestart, fresh, falseNotice>>
            /\ spawns' = {} /\ tied' = {} /\ named' = {} /\ UNCHANGED <<maker, calls, blamed>>
            /\ IF park = "fixed"
               THEN known' = {} /\ toldEnded' = {} /\ stalled' = {} /\ waiting' = {} /\ reported' = 0
                    /\ dq' = dq \o CountLines0 \o <<DoneLine>>
               ELSE UNCHANGED <<known, reported, toldEnded, stalled, waiting>> /\ dq' = Append(dq, DoneLine)
       ELSE ReapWith(zero, <<DoneLine>>) /\ falseRestart' = (falseRestart \/ Parks) /\ UNCHANGED <<fresh, falseNotice>>

\* The driver takes an agent's notification. `keepEnded`: the v1.0.38 Antigravity fault that ignored reported
\* sub-agent kills/lists and accumulated ended workers in `known`. An agent's first report that carries a task name
\* joins every open spawn call of that name (MuseAgents._spawned).
ReadAgent(m, see, keepEnded) ==
    LET begins == m.kind \in {"start", "wait"}
        k == IF ~see \/ m.kind = "step" THEN known
             ELSE IF begins THEN known \cup {m.agent}
             ELSE IF keepEnded THEN known
             ELSE known \ {m.agent}
        wt == IF ~see \/ m.kind = "step" THEN waiting
              ELSE IF m.kind = "wait" THEN waiting \cup {m.agent}
              ELSE waiting \ {m.agent}
        \* a step or new work of an agent is live again, and an ended one is no longer known; an item that still
        \* waits, reported again as it was, shows nothing new, and a stalled one stays stalled
        st == IF m.kind = "wait" /\ m.agent \in waiting THEN stalled ELSE stalled \ {m.agent}
    IN /\ known' = k /\ waiting' = wt \cap k /\ stalled' = st \cap k /\ hq' = Tail(hq)
       /\ spawns' = IF see /\ begins /\ m.task # ""
                    THEN {(IF s.task = m.task THEN [s EXCEPT !.items = @ \cup {m.agent}] ELSE s) : s \in spawns}
                    ELSE spawns
       /\ Report(Cardinality(k \ (st \cap k)))
       /\ UNCHANGED <<open, host, running, busy, falseRestart, fresh, falseNotice, toldEnded, maker, calls, tied,
                      named, blamed>>

\* The driver takes a notification of a spawn call. Its start opens it, tied or not by the rule (Ties): "turn", when
\* another call of its task name started earlier in this turn, and then with every call of that name still open;
\* "open", only with a call of that name open now; "none", never. Its answer closes it, and a failure of a call that
\* is not tied stalls the one item of its window, when it still waits; blamed records it.
ReadCall(m) ==
    LET c == m.agent
        mine == {s \in spawns : s.call = c}
        same == {s.call : s \in {x \in spawns : x.task = m.task}}
        tie == IF Ties = "turn" THEN m.task \in named ELSE IF Ties = "open" THEN same # {} ELSE FALSE
        hit == IF m.kind = "callfail" /\ c \notin tied
               THEN UNION {(IF Cardinality(s.items) = 1 THEN s.items \cap waiting ELSE {}) : s \in mine}
               ELSE {}
    IN /\ hq' = Tail(hq)
       /\ IF m.kind = "call"
          THEN /\ spawns' = spawns \cup {[call |-> c, task |-> m.task, items |-> {}]}
               /\ tied' = IF tie THEN tied \cup same \cup {c} ELSE tied
               /\ named' = named \cup {m.task}
               /\ UNCHANGED <<stalled, blamed, reported, dq>>
          ELSE /\ spawns' = spawns \ mine /\ tied' = tied \ {c} /\ UNCHANGED named
               /\ stalled' = stalled \cup hit
               /\ blamed' = [a \in Agents |-> IF a \in hit THEN c ELSE blamed[a]]
               /\ Report(Cardinality(known \ (stalled \cup hit)))
       /\ UNCHANGED <<open, host, running, known, busy, falseRestart, fresh, falseNotice, toldEnded, waiting, maker,
                      calls>>

\* The driver takes the harness's next notification, in a turn or on a kept host (Turn.idle). Its turn's done ends the
\* turn, keeping the host or not (`keep`, from KeepChoices).
ReadWithPK(see, keepEnded, zero, keep, park) ==
    /\ up /\ host /\ hq # <<>>
    /\ LET m == Head(hq) IN
       IF m.kind = "done" THEN keep \in KeepChoices /\ EndWith(zero, keep, park)
       ELSE IF m.kind \in {"call", "callok", "callfail"} THEN ReadCall(m)
       ELSE ReadAgent(m, see, keepEnded)
    /\ UNCHANGED <<turns, work, spawned, sOpen, sCount, sBusy, up>>

ReadWithP(see, zero, keep, park) == ReadWithPK(see, FALSE, zero, keep, park)

ReadWith(see, zero, keep) == ReadWithP(see, zero, keep, "fixed")

\* The turn ends another way: the harness fails, its RPC stream closes, or a stop cancels it. The host is reaped.
FailWith(zero) ==
    /\ up /\ open
    /\ open' = FALSE /\ ReapWith(zero, <<DoneLine>>)
    /\ UNCHANGED <<turns, work, spawned, sOpen, sCount, sBusy, up, falseRestart, fresh, falseNotice>>

\* The harness refuses the open turn alone and stays up (Codex's turn/completed with status failed or interrupted, a
\* provider's refusal such as OpenAI's cyber_policy: backends.codex_incomplete, Failure.turn_only): the turn ends in its
\* error and the host is kept as at a good end (busy, then done; the count stays), its agents with it, for the next turn
\* (Stella, 2026-12-18: each refusal reaped ~60 workers; models/RpcWake.tla TurnRefused). Only a harness that keeps a
\* host, and only Codex's: a turn Muse fails reaps its host (FailWith), so a harness with spawn calls has no refusal.
\* FailWith is every other failure, and a refusal with nothing to keep.
Refuse ==
    /\ up /\ open /\ host /\ Keeps /\ ~Parks /\ Calls = {}
    /\ open' = FALSE /\ busy' = TRUE /\ dq' = dq \o BusyLines(TRUE) \o <<DoneLine>>
    /\ UNCHANGED <<turns, work, host, running, spawned, hq, known, reported, sOpen, sCount, sBusy, up, falseRestart,
                   fresh, falseNotice, toldEnded, stalled>>
    /\ UNCHANGED callVars

\* A kept host ends with no turn open (Turn.release): the person's stop, the harness closing, or the grace passing
\* with nothing on it; a parked one when it does work of its own or closes (Turn.parked_idle). Zero, then busy false;
\* no done, since no turn is open.
Release ==
    /\ up /\ host /\ ~open
    /\ ReapWith(TRUE, <<>>)
    /\ UNCHANGED <<turns, work, open, spawned, sOpen, sCount, sBusy, up, falseRestart, fresh, falseNotice>>

\* The server reads the driver's next line.
Serve ==
    /\ dq # <<>>
    /\ LET l == Head(dq) IN
       CASE l.kind = "count" -> sCount' = l.n /\ UNCHANGED <<sOpen, sBusy>>
         [] l.kind = "busy"  -> sBusy' = (l.n = 1) /\ UNCHANGED <<sOpen, sCount>>
         [] OTHER            -> sOpen' = FALSE /\ UNCHANGED <<sCount, sBusy>>
    /\ dq' = Tail(dq)
    /\ UNCHANGED <<turns, work, open, host, running, spawned, hq, known, reported, busy, up, falseRestart, fresh,
                   falseNotice, toldEnded, stalled>>
    /\ UNCHANGED callVars

\* The driver crashes; the harness and its agents end with it. What it wrote before is still read.
Crash ==
    /\ up
    /\ up' = FALSE /\ open' = FALSE /\ host' = FALSE /\ running' = {} /\ hq' = <<>> /\ known' = {} /\ reported' = 0
    /\ busy' = FALSE /\ toldEnded' = {} /\ stalled' = {} /\ CallsReset
    /\ UNCHANGED <<turns, work, spawned, dq, sOpen, sCount, sBusy, falseRestart, fresh, falseNotice>>

\* The server sees the exit (Supervisor::exited: the open turn is cut, the count and busy reset) and starts the driver
\* again.
Restart ==
    /\ ~up /\ dq = <<>>
    /\ up' = TRUE /\ sOpen' = FALSE /\ sCount' = 0 /\ sBusy' = FALSE /\ fresh' = TRUE
    /\ UNCHANGED <<turns, work, open, host, running, spawned, hq, known, reported, busy, dq, falseRestart, falseNotice,
                   toldEnded, stalled>>
    /\ UNCHANGED callVars

\* The agents the driver's stall timer may mark: on a harness that parks (Antigravity), any it knows; on any other,
\* only one still waiting to start (Muse's; Codex and Grok report no agent waiting, and have no timer).
Stallable == IF Parks THEN known ELSE waiting

\* The driver's stall timer (Turn._stall_check): some agents that showed no step for child_stall_ms are marked stalled
\* (Stall), or, on a harness that parks, stalled ones are live again, their transcript grown (Revive); the count it
\* writes is the live ones (`counted`: FALSE is the fault, the driver that counts a stalled agent as a pip).
StallWith(S, counted) ==
    /\ up /\ host /\ S # {} /\ S \subseteq Stallable \ stalled
    /\ stalled' = stalled \cup S
    /\ IF counted THEN Report(Cardinality(known \ stalled')) ELSE UNCHANGED <<reported, dq>>
    /\ UNCHANGED <<turns, work, open, host, running, spawned, hq, known, busy, sOpen, sCount, sBusy, up, falseRestart,
                   fresh, falseNotice, toldEnded>>
    /\ UNCHANGED callVars
Stall(S) == StallWith(S, TRUE)
\* A step of theirs the timer sees (their transcripts grew) is work they did: bounded by MaxWork as a Step is. Muse's
\* timer looks at no transcript: its stalled agent is live again only by a report that shows it changed (ReadAgent).
Revive(S) ==
    /\ up /\ host /\ Parks /\ S # {} /\ S \subseteq stalled /\ work < MaxWork
    /\ stalled' = stalled \ S /\ work' = work + 1 /\ Report(Cardinality(known \ stalled'))
    /\ UNCHANGED <<turns, open, host, running, spawned, hq, known, busy, sOpen, sCount, sBusy, up, falseRestart,
                   fresh, falseNotice, toldEnded>>
    /\ UNCHANGED callVars

\* The harness's own steps with its agents and spawn calls: with none (Calls empty), a start as before. The calls a
\* step could be of are picked by their state first: a trace check holds two hundred call ids and as many agents, and
\* asks of every step of the trace whether it is one of these (four minutes a trace when each pair was tried).
Spawning ==
    \/ \E a \in Agents : \E w \in (IF Calls = {} THEN {FALSE} ELSE BOOLEAN) : StartAs(a, NoCall, w)
    \/ \E c \in {x \in Calls : calls[x].state \in {"open", "late"}} : \E a \in Agents : \E w \in BOOLEAN :
           StartAs(a, c, w)
    \/ \E c \in {x \in Calls : calls[x].state = "new"} : \E t \in Tasks : CallStart(c, t)
    \/ \E c \in {x \in Calls : calls[x].state = "open"} : \E ok \in BOOLEAN : CallEnd(c, ok)

\* note: the driver adds its note to a new host's prompt when it is owed (this driver), or never (the one before it).
NextNote(see, zero, park, note) ==
    \/ SendWith(note /\ NoteOwed) \/ ParentDone \/ Serve \/ Crash \/ Restart \/ Release
    \/ Spawning
    \/ \E a \in Agents : Step(a) \/ \E told \in BOOLEAN : Finish(a, told)
    \/ \E S \in SUBSET Stallable : Stall(S)
    \/ \E S \in SUBSET stalled : Revive(S)
    \/ \E keep \in BOOLEAN : ReadWithP(see, zero, keep, park)
    \/ FailWith(zero) \/ Refuse

NextAll(see, zero, park) == NextNote(see, zero, park, TRUE)

NextWith(see, zero) == NextAll(see, zero, "fixed")

\* On a harness that parks, a sub-agent at work in a turn ends (agy holds the prompt open for it, so its turn ends only
\* after; an end never reported is the form agy uses).
Fairness(see, zero) ==
    /\ WF_vars(ParentDone) /\ WF_vars(\E keep \in BOOLEAN : ReadWith(see, zero, keep)) /\ WF_vars(Serve)
    /\ WF_vars(Restart)
    /\ \A a \in Agents : WF_vars(Parks /\ open /\ Finish(a, FALSE))

Spec == Init /\ [][NextWith(TRUE, TRUE)]_vars /\ Fairness(TRUE, TRUE)

\* The spec's safety part, which a finite trace can meet (RpcChildAgentsTrace.tla).
SafeSpec == Init /\ [][NextWith(TRUE, TRUE)]_vars

TypeOK ==
    /\ turns \in 0..MaxTurn /\ work \in 0..MaxWork /\ open \in BOOLEAN /\ host \in BOOLEAN /\ up \in BOOLEAN
    /\ sOpen \in BOOLEAN /\ busy \in BOOLEAN /\ sBusy \in BOOLEAN
    /\ running \subseteq Agents /\ spawned \subseteq Agents /\ known \subseteq Agents /\ toldEnded \subseteq Agents
    /\ reported \in 0..Cardinality(Agents) /\ sCount \in 0..Cardinality(Agents)
    /\ open => host /\ falseRestart \in BOOLEAN /\ fresh \in BOOLEAN /\ falseNotice \in BOOLEAN
    /\ stalled \subseteq known /\ waiting \subseteq known
    /\ \A a \in Agents : maker[a] \in Calls \cup {NoCall, NoRoot} /\ blamed[a] \in Calls \cup {NoCall}
    /\ \A c \in Calls : calls[c].state \in {"new", "open", "late", "over"} /\ calls[c].task \in Tasks \cup {""}
    /\ \A s \in spawns : s.call \in Calls /\ s.task \in Tasks /\ s.items \subseteq Agents
    /\ tied \subseteq {s.call : s \in spawns} /\ named \subseteq Tasks

\* Notifications or lines still in flight.
Quiet == hq = <<>> /\ dq = <<>>

\* Drain never cuts an agent's work: while one runs, the server counts the session as working.
DrainSafe == running # {} => sOpen \/ sCount > 0 \/ sBusy

\* The driver's count never drops below the agents running: it has every agent whose start it has read.
NeverUnder ==
    running \subseteq known \cup {hq[i].agent : i \in {j \in DOMAIN hq : hq[j].kind \in {"start", "wait"}}}

\* What the server shows, once the lines in flight are read, is at least the number of agents running that the driver
\* does not show stalled (a stalled one runs, by agy's word, and shows no step: Stall).
ShownCovers == Quiet => sCount >= Cardinality(running \ stalled)

\* A stalled agent is no pip: the count the driver last wrote is its live agents, never one it shows stalled.
CountIsLive == up => reported = Cardinality(known \ stalled)

\* Off a harness that parks, only an agent admitted and not started is ever shown stalled: one that runs never is
\* (Muse sends no update while a child works, so quiet is no sign), and where no agent is reported waiting (Codex,
\* Grok) none is.
StalledWaits == ~Parks => stalled \subseteq waiting

\* A spawn call that fails ends its own child's row and never another's: the agent a call's failure stalled is the one
\* that call made.
OwnChildOnly == \A a \in Agents : blamed[a] # NoCall => maker[a] = blamed[a]

\* A count never outlives its turn but on a host the server knows is kept: once the server has the turn's done, or
\* the driver's exit, it holds zero unless the driver said busy.
ZeroWhenIdle == ~sOpen /\ ~sBusy => sCount = 0

\* And so it never stays above zero forever: every count is followed by zero, or, where the harness keeps its host,
\* by the turn's end on a host the server knows is kept (its agents may run as long as they like, and an end never
\* reported holds the count until the person's stop ends the host).
CountSettles == [](sCount > 0 => <>(sCount = 0 \/ (Keeps /\ ~sOpen /\ sBusy)))

\* A parked host runs nothing while the AI shows stopped: a host neither in a turn nor said busy has no agent with work.
ParkedQuiet == (up /\ host /\ ~open /\ ~busy) => running = {}

\* A harness that parks is never ended at a turn that ended well with nothing on it: its next load in a new process,
\* which it reports to the AI as a server restart, follows only a real one (a stop, a failure, its own work while
\* parked, its closing, the driver's exit).
NoFalseRestart == ~falseRestart

\* No sub-agent whose end the harness reported (killed, closed, or listed idle/gone) stays counted once read.
NoPhantomEnded == hq = <<>> => known \cap toldEnded = {}

\* What a parking harness tells the AI on a load into a new process (a server restart stopped its work) is true, or is
\* answered in the same prompt by the driver's note naming what really ended the old host.
NoFalseNotice == ~falseNotice

\* Deliberate faults, each a driver this model must reject. ZeroOnSuccess is the driver before this model: zero only
\* when the parent's turn completed, none when the turn failed or was stopped. Blind is the driver before Codex's
\* multi-agent v2 reports: it reads only collabAgentToolCall items, so it never sees an agent start.
ZeroOnSuccessNext ==
    \/ Send \/ ParentDone \/ Serve \/ Crash \/ Restart \/ Release
    \/ \E a \in Agents : Start(a) \/ \E told \in BOOLEAN : Finish(a, told)
    \/ \E keep \in BOOLEAN : ReadWith(TRUE, TRUE, keep)
    \/ FailWith(FALSE)
ZeroOnSuccessSpec == Init /\ [][ZeroOnSuccessNext]_vars /\ Fairness(TRUE, TRUE)
BlindSpec == Init /\ [][NextWith(FALSE, TRUE)]_vars /\ Fairness(FALSE, TRUE)
\* The driver before parking (and #554's): Antigravity's host reaped at every turn's end. NoFalseRestart rejects it.
ParkReapSpec == Init /\ [][NextAll(TRUE, TRUE, "reap")]_vars /\ Fairness(TRUE, TRUE)
\* A park that leaves the count as the turn left it (the tracker not started afresh). ZeroWhenIdle rejects it.
ParkStaleSpec == Init /\ [][NextAll(TRUE, TRUE, "stale")]_vars /\ Fairness(TRUE, TRUE)
\* The driver before the note (backends.reload_note): a new host after a stop or failure says nothing of agy's notice.
\* NoFalseNotice rejects it.
NoNoteSpec == Init /\ [][NextNote(TRUE, TRUE, "fixed", FALSE)]_vars /\ Fairness(TRUE, TRUE)
\* AntigravityAgents before v1.0.39: ignored manage_subagents kill/list, keeping ended workers in `known`.
StaleKillNext ==
    \/ Send \/ ParentDone \/ Serve \/ Crash \/ Restart \/ Release
    \/ \E a \in Agents : Start(a) \/ \E told \in BOOLEAN : Finish(a, told)
    \/ \E keep \in BOOLEAN : ReadWithPK(TRUE, TRUE, TRUE, keep, "fixed")
    \/ FailWith(TRUE)
StaleKillSpec == Init /\ [][StaleKillNext]_vars /\ Fairness(TRUE, TRUE)
\* The driver before child_stall_ms: an agent agy reports running with no step for 17 minutes stays a live pip.
\* CountIsLive rejects it.
StallCountedNext ==
    \/ Send \/ ParentDone \/ Serve \/ Crash \/ Restart \/ Release
    \/ \E a \in Agents : Start(a) \/ Step(a) \/ \E told \in BOOLEAN : Finish(a, told)
    \/ \E S \in SUBSET known : StallWith(S, FALSE)
    \/ \E keep \in BOOLEAN : ReadWith(TRUE, TRUE, keep)
    \/ FailWith(TRUE)
StallCountedSpec == Init /\ [][StallCountedNext]_vars /\ Fairness(TRUE, TRUE)
\* The drivers before the tie by task name (Ties): no instance of their own, since the rule is a constant. "none" is
\* round two's (WRpcSpawnUntied.cfg), "open" round three's (WRpcSpawnForgot.cfg); OwnChildOnly rejects each.
=============================================================================
