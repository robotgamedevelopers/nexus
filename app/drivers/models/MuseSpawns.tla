------------------------------ MODULE MuseSpawns ------------------------------
\* A Muse AI's sub-agent spawn calls as the v2 driver reads them (app/drivers/muse_spawns.h: MuseSpawns, kept by the
\* Muse adapter, app/drivers/adapters.cpp), ported from v1's models/RpcChildAgents.tla (its spawn calls) and
\* models/SpawnSlots.tla (its stuck session), main at e83970d9a (#2149).
\*
\* Aurora, 2026-12-21: after Muse resumed her session from an older checkpoint, its sub-agent id counter went back,
\* and each spawn whose reused id collided with an owner Muse still held was admitted and then failed with "owner
\* attempt predecessor conflicts with the durable admission". Each left its subagent item accepted, with no update and
\* no end: a running child for ever (32 of them showed), and one of the root's slots held for good.
\*
\* The harness. A turn is sent (Send) and ends (ParentDone). In it the AI calls subagent_spawn with a task name
\* (CallStart: a "call"). Muse reports the item of the child a call makes, under main/<task name>/<n> (StartAs with the
\* call): admitted and not started ("wait", controlStatus accepted) or running ("start"); while the call is open or, as
\* feared and never recorded, after its answer ("late"), in this turn or a later one on the same host. A sub-agent's own
\* child carries no task name of the AI's (StartAs with NoRoot: its path is main/<task>/<n>/...). Muse answers a call
\* (CallEnd): it succeeded, or it failed, with the admission conflict or another cause; a failed call made no child, or
\* one that never starts. A waiting child may start (Run), be reported again as it was (Same: Muse sends an item again
\* unchanged, fixtures/muse-1.4.25-subagent-wait.json messages 10 and 11), or end (End). The host may end at any point
\* (Restart): the driver, the harness and its children end with it, and the next host has a new adapter.
\*
\* The driver (Read takes the next notification, in order). It counts each child it is told of (known), keeps which
\* still wait (waiting), and keeps each open spawn call with the items of its task name first reported while it was
\* open (spawns). A call that fails stalls the one item of its window, when that item still waits (ReadCallEnd): it is
\* no pip (the count written leaves it out: CountIsLive), and it comes back only when its status changes (ReadAgent).
\* Nothing in Muse's stream ties a call to its child's item but the task name and the order, so a call is tied, and its
\* failure stalls nothing, when it could take another call's child for its own. Ties is the rule:
\*   "count" this driver: another call of its task name is open, or a call of that name answered on this host may yet
\*           report its child's item late: owing[t], the calls of t answered or dropped at their turn's end less the
\*           items of t first reported on this host, is above zero (a call makes at most one item, so at zero none is
\*           still to come); and then every open call of that name is tied with it;
\*   "noopen" the count alone, open calls forgotten (WMuseSpawnsNoOpen: two calls of one name open at once);
\*   "turn"  v1's at #2149: another call of its task name started earlier in this turn (named), which a turn's end
\*           forgets, so a child's item that comes late in the next turn joins a later call of its name
\*           (WMuseSpawnsCrossed, the third thing #2149's last read recorded);
\*   "open"  #2149's third round: only calls open at once (WMuseSpawnsForgot);
\*   "none"  #2149's second round: no call is tied (WMuseSpawnsUntied).
\* maker is the harness's truth, the call that made each child, and blamed the history of which call's failure stalled
\* it: OwnChildOnly says a failed call stalls only the child it made. A second difference from v1, deliberate and held
\* by OwnChildOnly here: v1 tied a call to every earlier call of its name in the turn; "count" ties it only while an
\* item of that name may still come, so a call after one answered with its own item is not tied, and an AI that
\* spawns again after each conflict has each failed child hidden. All of this rests on the order Muse reports in, a
\* spawn's item before its call's answer, which is the order of its recorded successful spawn
\* (fixtures/muse-1.4.25-subagent-wait.json); for a failed one it is constructed, never recorded. An item that comes
\* after its call's answer ("late") is never stalled by that call, and its name stays owed until it comes.
\*
\* The stuck session (stuck, the code's; seen and lines, the model's own). The AI is told to stop spawning and ask the
\* person for a fresh session when, and only when, a spawn of its own failed with the admission conflict on this host
\* (ReadCallEnd with the conflict), and once a host: the line is owed, and steered into a turn the session manager has
\* open, once a turn (Tell, tried). Muse's answer says whether the turn took it (Took), or refused it, having ended
\* (Refused): then it is owed to the next turn. Taken FALSE is the driver that calls it said once written, whatever
\* Muse answers (WMuseSpawnsUntaken: StuckKnown). A new host knows nothing of the last: a line still owed is lost with its host, and the next such failure
\* says it again. Nothing else owes the line: what a read of the session's log before a resume finds is no failure
\* seen on this host. Once FALSE is the driver that says the line at every such failure (WMuseSpawnsTwice: SaidOnce);
\* Seen FALSE the one that owes it at a host's start from that read (WMuseSpawnsUnseen: SaidOnSight).
\*
\* Not modelled, and held by the unit tests (app/drivers/tests/muse_spawns_test.cpp): Muse's two waiting statuses
\* (accepted, starting) are one here; a task name the driver cannot use (none, or one holding "/"), whose call ties
\* and stalls nothing; an item/started sent twice (an item joins a window only at its first sight); which field of a
\* failed call carries the conflict. Muse's own stall timer (server_limits child_stall_ms) is another row's.
\*
\* Bound to the code by app/drivers/tests/muse_spawns_walk.cpp (MuseSpawnsTrace.tla).
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Agents,     \* the children a host may report
    Calls,      \* the ids of the AI's spawn calls a host may see
    Tasks,      \* the task names a spawn call may give
    MaxTurn,    \* bounds the state space: turns sent in all
    MaxHosts,   \* bounds the state space: host restarts in all
    MaxSteps,   \* bounds the state space: Run and Same in all
    Ties,       \* "count" (this driver), "noopen", "turn", "open" or "none" (the faulty drivers)
    Once,       \* TRUE: the stuck line once a host (this driver); FALSE: at every such failure
    Seen,       \* TRUE: owed only on a failure seen (this driver); FALSE: also at a host's start from the log
    Taken       \* TRUE: said when Muse takes the steer (this driver); FALSE: when it is written

ASSUME Ties \in {"count", "noopen", "turn", "open", "none"} /\ Once \in BOOLEAN /\ Seen \in BOOLEAN
       /\ Taken \in BOOLEAN

\* maker: a child no call made yet on this host, and one made by a sub-agent of the AI's (no call of the AI's).
NoCall == ""
NoRoot == "-"

VARIABLES
    turns,      \* turns sent so far
    inTurn,     \* the harness's turn is open (sent, its done not yet reported)
    hosts,      \* host restarts so far
    steps,      \* Run and Same so far
    calls,      \* the harness's spawn calls on this host: state, task name, failed
    maker,      \* the harness's truth: the call that made each child on this host (NoCall, NoRoot or a call)
    life,       \* the harness's truth: each child "none", "wait", "run" or "ended"
    hq,         \* the harness's notifications the driver has not yet read
    open,       \* the session manager has a turn open (sent; its done not yet read)
    known,      \* the children the driver counts (HarnessAdapter.active_children_)
    waiting,    \* those whose status still reads admitted and not started (MuseSpawns.waiting)
    stalled,    \* those a failed call's answer stalled: no pip (MuseSpawns.stalled)
    spawns,     \* the open spawn calls, each with its task name and the items of its window (MuseSpawns.calls)
    tied,       \* the open spawn calls whose failure stalls nothing (MuseSpawns.tied)
    owing,      \* each task name: its calls answered or dropped on this host less its items seen (MuseSpawns.owing)
    named,      \* the task names of this turn's calls, open or answered (MuseSpawns.named)
    reported,   \* the count the driver last wrote (ChildAgents.count)
    stuck,      \* the stuck line on this host: "no", "owed", "sent" or "said" (MuseSpawns.stuck)
    tried,      \* this turn was asked to take the stuck line (HarnessAdapter.muse_stuck_tried)
    blamed,     \* history: the failed call whose answer stalled each child on this host (NoCall: none)
    seen,       \* history: a spawn failed with the admission conflict on this host
    lines       \* history: how often a turn took the stuck line on this host

harness == <<turns, inTurn, hosts, steps, calls, maker, life, hq>>
code == <<open, known, waiting, stalled, spawns, tied, owing, named, reported, stuck, tried>>
history == <<blamed, seen, lines>>
vars == <<harness, code, history>>

\* A call not yet made, answered with its child's item still to come ("late"), and done with ("over").
NewCall == [state |-> "new", task |-> "", failed |-> FALSE]

\* A notification: its kind, the child or call it is of, the task name it carries (a call's start, and the first
\* report of the item a call made; "" for every other), and whether a failed call's answer carries the conflict.
Msg(kind, who, task, conflict) == [kind |-> kind, who |-> who, task |-> task, conflict |-> conflict]

Init ==
    /\ turns = 0 /\ inTurn = FALSE /\ hosts = 0 /\ steps = 0
    /\ calls = [c \in Calls |-> NewCall] /\ maker = [a \in Agents |-> NoCall] /\ life = [a \in Agents |-> "none"]
    /\ hq = <<>>
    /\ open = FALSE /\ known = {} /\ waiting = {} /\ stalled = {} /\ spawns = {} /\ tied = {}
    /\ owing = [t \in Tasks |-> 0] /\ named = {} /\ reported = 0 /\ stuck = "no"
    /\ tried = FALSE
    /\ blamed = [a \in Agents |-> NoCall] /\ seen = FALSE /\ lines = 0

TypeOK ==
    /\ turns \in 0..MaxTurn /\ inTurn \in BOOLEAN /\ hosts \in 0..MaxHosts /\ steps \in 0..MaxSteps
    /\ \A c \in Calls : calls[c].state \in {"new", "open", "late", "over"} /\ calls[c].task \in Tasks \cup {""}
                        /\ calls[c].failed \in BOOLEAN
    /\ \A a \in Agents : maker[a] \in Calls \cup {NoCall, NoRoot} /\ life[a] \in {"none", "wait", "run", "ended"}
                         /\ blamed[a] \in Calls \cup {NoCall}
    /\ open \in BOOLEAN /\ known \subseteq Agents /\ waiting \subseteq known /\ stalled \subseteq known
    /\ \A s \in spawns : s.call \in Calls /\ s.task \in Tasks /\ s.items \subseteq Agents
    /\ tied \subseteq {s.call : s \in spawns} /\ DOMAIN owing = Tasks /\ \A t \in Tasks : owing[t] \in Int
    /\ named \subseteq Tasks
    /\ reported \in 0..Cardinality(Agents) /\ stuck \in {"no", "owed", "sent", "said"}
    /\ tried \in BOOLEAN
    /\ seen \in BOOLEAN /\ lines \in Nat

\* ---------------------------------------------------------------- the harness

\* A turn is sent: the session manager opens it, and Muse's turn starts.
Send ==
    /\ ~open /\ ~inTurn /\ turns < MaxTurn
    /\ turns' = turns + 1 /\ inTurn' = TRUE /\ open' = TRUE /\ tried' = FALSE
    /\ UNCHANGED <<hosts, steps, calls, maker, life, hq>>
    /\ UNCHANGED <<known, waiting, stalled, spawns, tied, owing, named, reported, stuck>> /\ UNCHANGED history

\* The AI calls subagent_spawn with task name t; Muse reports the call's item started.
CallStart(c, t) ==
    /\ inTurn /\ calls[c].state = "new"
    /\ calls' = [calls EXCEPT ![c] = [state |-> "open", task |-> t, failed |-> FALSE]]
    /\ hq' = Append(hq, Msg("call", c, t, FALSE))
    /\ UNCHANGED <<turns, inTurn, hosts, steps, maker, life>> /\ UNCHANGED code /\ UNCHANGED history

\* Muse reports child a's item for the first time: made by call c (open, or late), under main/<its task>/, or by a
\* sub-agent (NoRoot), with no task name of the AI's. w: it reads admitted and not started. A call makes one child; a
\* failed call's child never starts.
StartAs(a, c, w) ==
    /\ life[a] = "none" /\ maker[a] = NoCall
    /\ IF c = NoRoot
       THEN UNCHANGED calls
       ELSE /\ calls[c].state \in {"open", "late"} /\ \A b \in Agents : maker[b] # c
            /\ calls[c].failed => w
            /\ calls' = IF calls[c].state = "late" THEN [calls EXCEPT ![c].state = "over"] ELSE calls
    /\ maker' = [maker EXCEPT ![a] = c]
    /\ life' = [life EXCEPT ![a] = IF w THEN "wait" ELSE "run"]
    /\ hq' = Append(hq, Msg(IF w THEN "wait" ELSE "start", a, IF c = NoRoot THEN "" ELSE calls[c].task, FALSE))
    /\ UNCHANGED <<turns, inTurn, hosts, steps>> /\ UNCHANGED code /\ UNCHANGED history

\* Muse answers an open call: it succeeded, or it failed (conflict: with the admission conflict). A call that failed
\* made no child, or one still waiting, which never starts.
CallEnd(c, ok, conflict) ==
    /\ calls[c].state = "open" /\ (conflict => ~ok)
    /\ ~ok => \A a \in Agents : maker[a] = c => life[a] = "wait"
    /\ calls' = [calls EXCEPT ![c] = [state |-> IF \E a \in Agents : maker[a] = c THEN "over" ELSE "late",
                                      task |-> calls[c].task, failed |-> ~ok]]
    /\ hq' = Append(hq, Msg(IF ok THEN "callok" ELSE "callfail", c, "", conflict))
    /\ UNCHANGED <<turns, inTurn, hosts, steps, maker, life>> /\ UNCHANGED code /\ UNCHANGED history

\* A waiting child starts: its status changes. A failed call's child never does.
Run(a) ==
    /\ life[a] = "wait" /\ steps < MaxSteps
    /\ maker[a] \in Calls => ~calls[maker[a]].failed
    /\ life' = [life EXCEPT ![a] = "run"] /\ steps' = steps + 1
    /\ hq' = Append(hq, Msg("start", a, "", FALSE))
    /\ UNCHANGED <<turns, inTurn, hosts, calls, maker>> /\ UNCHANGED code /\ UNCHANGED history

\* Muse sends a waiting child's item again, unchanged.
Same(a) ==
    /\ life[a] = "wait" /\ steps < MaxSteps
    /\ steps' = steps + 1 /\ hq' = Append(hq, Msg("wait", a, "", FALSE))
    /\ UNCHANGED <<turns, inTurn, hosts, calls, maker, life>> /\ UNCHANGED code /\ UNCHANGED history

\* A child ends, and Muse says so (resultReady, closed, or its item completed).
End(a) ==
    /\ life[a] \in {"wait", "run"}
    /\ life' = [life EXCEPT ![a] = "ended"] /\ hq' = Append(hq, Msg("end", a, "", FALSE))
    /\ UNCHANGED <<turns, inTurn, hosts, steps, calls, maker>> /\ UNCHANGED code /\ UNCHANGED history

\* The turn completes. A call still open gets no answer, and its child's item may yet come, in a later turn.
ParentDone ==
    /\ inTurn
    /\ inTurn' = FALSE /\ hq' = Append(hq, Msg("done", "", "", FALSE))
    /\ calls' = [c \in Calls |-> IF calls[c].state = "open"
                                 THEN [calls[c] EXCEPT !.state = IF \E a \in Agents : maker[a] = c THEN "over"
                                                                 ELSE "late"]
                                 ELSE calls[c]]
    /\ UNCHANGED <<turns, hosts, steps, maker, life>> /\ UNCHANGED code /\ UNCHANGED history

\* ---------------------------------------------------------------- the driver

\* The live count: the children counted and not stalled.
Live(k, st) == Cardinality(k \ st)

\* The turn's done (MuseSpawns.turn_ended): the session manager's turn closes; every open call is dropped (its answer
\* will not come), and counts as answered for its name (its child's item may yet come); the turn's names are forgotten.
ReadDone ==
    /\ open' = FALSE /\ spawns' = {} /\ tied' = {} /\ named' = {}
    /\ owing' = [t \in Tasks |-> owing[t] + Cardinality({s \in spawns : s.task = t})]
    /\ UNCHANGED <<known, waiting, stalled, reported, stuck, tried>> /\ UNCHANGED history

\* A call starts (MuseSpawns.call_seen, item/started): it opens, tied or not by the rule.
ReadCallStart(m) ==
    LET c == m.who
        t == m.task
        same == {s.call : s \in {x \in spawns : x.task = t}}
        tie == CASE Ties = "count" -> same # {} \/ owing[t] > 0
                 [] Ties = "noopen" -> owing[t] > 0
                 [] Ties = "turn" -> t \in named
                 [] Ties = "open" -> same # {}
                 [] OTHER -> FALSE
    IN /\ spawns' = spawns \cup {[call |-> c, task |-> t, items |-> {}]}
       /\ tied' = IF tie THEN tied \cup same \cup {c} ELSE tied
       /\ named' = named \cup {t}
       /\ UNCHANGED <<open, known, waiting, stalled, owing, reported, stuck, tried>> /\ UNCHANGED history

\* A call is answered (MuseSpawns.call_seen, item/completed): it closes, one more answered call of its name. A failure
\* of a call that is not tied stalls the one item of its window, when it still waits. A failure with the admission
\* conflict owes the stuck line, the first on this host, whether or not the call was open here.
ReadCallEnd(m) ==
    LET c == m.who
        mine == {s \in spawns : s.call = c}
        items == UNION {s.items : s \in mine}
        hit == IF m.kind = "callfail" /\ c \notin tied /\ mine # {} /\ Cardinality(items) = 1
               THEN items \cap waiting ELSE {}
        st == stalled \cup hit
        conflict == m.kind = "callfail" /\ m.conflict
    IN /\ spawns' = spawns \ mine /\ tied' = tied \ {c}
       /\ owing' = [t \in Tasks |-> owing[t] + Cardinality({s \in mine : s.task = t})]
       /\ stalled' = st
       /\ blamed' = [a \in Agents |-> IF a \in hit THEN c ELSE blamed[a]]
       /\ reported' = Live(known, st)
       /\ stuck' = IF conflict /\ (stuck = "no" \/ ~Once) THEN "owed" ELSE stuck
       /\ seen' = (seen \/ conflict)
       /\ UNCHANGED <<open, known, waiting, named, lines, tried>>

\* A child's item (the Muse adapter, then MuseSpawns.child_seen or child_gone). Its first report that carries a task
\* name (a spawn's item/started) joins every open call of that name, and is one more item of that name seen. A report
\* of an item still waiting, as it was, shows nothing new: a stalled one stays stalled; a start, or an end, does.
ReadAgent(m) ==
    LET a == m.who
        first == a \notin known
        begins == m.kind \in {"wait", "start"}
        k == IF begins THEN known \cup {a} ELSE known \ {a}
        wt == IF m.kind = "wait" THEN waiting \cup {a} ELSE waiting \ {a}
        st == IF m.kind = "wait" /\ a \in waiting THEN stalled ELSE stalled \ {a}
    IN /\ known' = k /\ waiting' = wt \cap k /\ stalled' = st \cap k
       /\ spawns' = IF begins /\ first /\ m.task # ""
                    THEN {(IF s.task = m.task THEN [s EXCEPT !.items = @ \cup {a}] ELSE s) : s \in spawns}
                    ELSE spawns
       /\ owing' = IF begins /\ first /\ m.task # "" THEN [owing EXCEPT ![m.task] = @ - 1] ELSE owing
       /\ reported' = Live(k, st \cap k)
       /\ UNCHANGED <<open, tied, named, stuck, tried>> /\ UNCHANGED history

\* The driver reads the next notification.
Read ==
    /\ hq # <<>>
    /\ LET m == Head(hq) IN
       IF m.kind = "done" THEN ReadDone
       ELSE IF m.kind = "call" THEN ReadCallStart(m)
       ELSE IF m.kind \in {"callok", "callfail"} THEN ReadCallEnd(m)
       ELSE ReadAgent(m)
    /\ hq' = Tail(hq)
    /\ UNCHANGED <<turns, inTurn, hosts, steps, calls, maker, life>>

\* The session manager writes the owed stuck line into a turn it has open, once a turn (MuseSpawns.stuck_sent).
Tell ==
    /\ open /\ stuck = "owed" /\ ~tried
    /\ stuck' = (IF Taken THEN "sent" ELSE "said") /\ tried' = TRUE
    /\ UNCHANGED harness /\ UNCHANGED <<open, known, waiting, stalled, spawns, tied, owing, named, reported>>
    /\ UNCHANGED history

\* Muse's answer to that steer, at any later point, in that turn, after it or in the next: the turn took the line
\* (MuseSpawns.stuck_said), or refused it (stuck_refused).
Answered(to) ==
    /\ stuck = "sent" /\ stuck' = to
    /\ UNCHANGED harness /\ UNCHANGED <<open, known, waiting, stalled, spawns, tied, owing, named, reported, tried>>
    /\ UNCHANGED <<blamed, seen>>
Took == Answered("said") /\ lines' = lines + 1
Refused == Answered("owed") /\ UNCHANGED lines

\* The host ends, at any point, and the next starts with a new adapter: what the last saw ends with it. Seen FALSE
\* owes the stuck line at once (the driver that owed it from a read of the session's log).
Restart ==
    /\ hosts < MaxHosts
    /\ hosts' = hosts + 1 /\ inTurn' = FALSE /\ hq' = <<>>
    /\ calls' = [c \in Calls |-> NewCall] /\ maker' = [a \in Agents |-> NoCall] /\ life' = [a \in Agents |-> "none"]
    /\ open' = FALSE /\ known' = {} /\ waiting' = {} /\ stalled' = {} /\ spawns' = {} /\ tied' = {}
    /\ owing' = [t \in Tasks |-> 0] /\ named' = {} /\ reported' = 0
    /\ stuck' = (IF Seen THEN "no" ELSE "owed") /\ tried' = FALSE
    /\ blamed' = [a \in Agents |-> NoCall] /\ seen' = FALSE /\ lines' = 0
    /\ UNCHANGED <<turns, steps>>

Next ==
    \/ Send \/ ParentDone \/ Read \/ Tell \/ Took \/ Refused \/ Restart
    \/ \E c \in Calls : \E t \in Tasks : CallStart(c, t)
    \/ \E a \in Agents : \E c \in Calls \cup {NoRoot} : \E w \in BOOLEAN : StartAs(a, c, w)
    \/ \E c \in Calls : \E ok, conflict \in BOOLEAN : CallEnd(c, ok, conflict)
    \/ \E a \in Agents : Run(a) \/ Same(a) \/ End(a)

Spec == Init /\ [][Next]_vars

\* ---------------------------------------------------------------- what must hold

\* A stalled child is no pip: the count last written is the children counted and not stalled.
CountIsLive == reported = Live(known, stalled)

\* Only a child admitted and not started is ever stalled: one that runs never is.
StalledWaits == stalled \subseteq waiting

\* A spawn call that fails stalls its own child and never another's.
OwnChildOnly == \A a \in Agents : blamed[a] # NoCall => maker[a] = blamed[a]

\* So a stalled child is one Muse never runs.
StalledNeverRuns == \A a \in stalled : life[a] # "run"

\* The stuck line is said at most once a host.
SaidOnce == lines <= 1

\* The stuck line is said only on a host where a spawn failed with the conflict.
SaidOnSight == lines > 0 => seen

\* The code's stuck is exactly what this host saw and said.
StuckKnown == (stuck # "no") = seen /\ (stuck = "said") = (lines > 0)
=============================================================================
