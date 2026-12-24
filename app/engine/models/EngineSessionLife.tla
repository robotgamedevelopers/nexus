------------------------- MODULE EngineSessionLife -------------------------
(* The life of one AI's sessions (app/engine/session_life.cpp): the person
   closes one, which archives it, and loads one back (v1.0.80's
   models/SessionLife.tla, on v2's order of steps). Each act is taken from a
   durable queue and done step by step, each step stored by itself; when the
   server goes in the middle, the act is done again from its start.

   What a crash does to the store itself is the store's own model; here every
   step is durable once taken.

   Fault selects a broken variant for the reversed witnesses:
     "bare"   an AI's last session is archived before a fresh one is made
     "again"  an act done again makes a fresh session again
     "silent" the prompts that waited in a closed session are not said
     "asis"   a close leaves the session's driver and queue as they are *)
EXTENDS Naturals, FiniteSets

CONSTANTS MaxId, MaxQueue, MaxTyped, MaxCrashes, Fault

VARIABLES
    s,        \* what is stored: a record of
              \*   open, arch   the open and the archived sessions
              \*   turn         those with a turn open
              \*   q, said      each session's queued prompts, and those a notice lists
              \*   stopped      the person stopped the AI
              \*   next         the id the next session made gets
    job,      \* the act being done: its kind ("none"), session, step, and whether it began with the AI's last session
    sent,     \* ghost: the prompts of each session that opened a turn
    typed,    \* ghost: the prompts the person gave each session
    fresh,    \* ghost: the sessions made by closes
    lasts,    \* ghost: the closes of an AI's last session
    crashes   \* ghost: how often the server went

vars == <<s, job, sent, typed, fresh, lasts, crashes>>

Ids == 1..MaxId
None == [kind |-> "none", id |-> 0, step |-> 0, last |-> FALSE]
Start == [open |-> {1}, arch |-> {}, turn |-> {}, q |-> [i \in Ids |-> 0], said |-> [i \in Ids |-> 0],
          stopped |-> FALSE, next |-> 2]

\* set_aside_session: the driver ended, what waited listed.
Aside(x, i) ==
    IF Fault = "asis" THEN x
    ELSE [x EXCEPT !.turn = @ \ {i}, !.q[i] = 0, !.said[i] = @ + (IF Fault = "silent" THEN 0 ELSE x.q[i])]
\* The /stop path: every session's turn ended and queue cleared (only archived ones besides the one being closed).
Stop(x) == [x EXCEPT !.stopped = TRUE, !.turn = {}, !.q = [i \in Ids |-> 0]]
Fresh(x) == [x EXCEPT !.open = @ \cup {x.next}, !.next = @ + 1]
Archive(x, i) == [x EXCEPT !.open = @ \ {i}, !.arch = @ \cup {i}]
Restore(x, i) == [x EXCEPT !.open = @ \cup {i}, !.arch = @ \ {i}]
IsLast(x, i) == x.open \ {i} = {}

\* The whole of an act, for the walk, which sees the store only once an act is done.
Closed(x, i) == LET a == Aside(x, i) IN Archive(IF IsLast(x, i) THEN Fresh(Stop(a)) ELSE a, i)
Loaded(x, i) == IF i \in x.arch THEN Restore(Aside(x, i), i) ELSE x

Init ==
    /\ s = Start /\ job = None /\ sent = [i \in Ids |-> 0] /\ typed = [i \in Ids |-> 0]
    /\ fresh = {} /\ lasts = 0 /\ crashes = 0

Idle == job.kind = "none"

Make ==
    /\ Idle /\ s.next <= MaxId
    /\ s' = Fresh(s)
    /\ UNCHANGED <<job, sent, typed, fresh, lasts, crashes>>

\* The person's prompt: its own turn, or behind the one open. It ends the AI's stop.
Sendable(x, i) == i \in x.open /\ (i \notin x.turn \/ x.q[i] < MaxQueue)
Sent(x, i) == IF i \in x.turn THEN [x EXCEPT !.q[i] = @ + 1, !.stopped = FALSE]
              ELSE [x EXCEPT !.turn = @ \cup {i}, !.stopped = FALSE]
Send(i) ==
    /\ Idle /\ Sendable(s, i) /\ typed[i] < MaxTyped
    /\ s' = Sent(s, i)
    /\ typed' = [typed EXCEPT ![i] = @ + 1]
    /\ sent' = IF i \in s.turn THEN sent ELSE [sent EXCEPT ![i] = @ + 1]
    /\ UNCHANGED <<job, fresh, lasts, crashes>>

\* The oldest queued prompt opens its turn once none is open (after a restart; a turn's own end is AppDrivers').
Drains(x) == {i \in x.open : i \notin x.turn /\ x.q[i] > 0 /\ ~x.stopped}
Drained(x) == LET d == Drains(x) IN [x EXCEPT !.turn = @ \cup d, !.q = [i \in Ids |-> IF i \in d THEN x.q[i] - 1 ELSE x.q[i]]]
Drain ==
    /\ Idle /\ Drains(s) # {}
    /\ sent' = [i \in Ids |-> IF i \in Drains(s) THEN sent[i] + 1 ELSE sent[i]]
    /\ s' = Drained(s)
    /\ UNCHANGED <<job, typed, fresh, lasts, crashes>>

Begun(kind, i) == [kind |-> kind, id |-> i, step |-> 1, last |-> kind = "close" /\ IsLast(s, i)]
AskClose(i) ==
    /\ Idle /\ i \in s.open /\ (IsLast(s, i) => s.next <= MaxId)
    /\ job' = Begun("close", i)
    /\ lasts' = lasts + (IF IsLast(s, i) THEN 1 ELSE 0)
    /\ UNCHANGED <<s, sent, typed, fresh, crashes>>
AskLoad(i) ==
    /\ Idle /\ i \in s.arch
    /\ job' = Begun("load", i)
    /\ UNCHANGED <<s, sent, typed, fresh, lasts, crashes>>

\* The steps of a close, in order; one that is not the AI's last session's has no stop and no fresh session.
CloseStep ==
    /\ job.kind = "close"
    /\ LET i == job.id
           makes == job.last \/ (Fault = "again" /\ lasts > 0)
           order == IF Fault = "bare" THEN <<"aside", "stop", "archive", "fresh">>
                    ELSE <<"aside", "stop", "fresh", "archive">>
           now == order[job.step]
       IN
       /\ s' = CASE now = "aside" -> Aside(s, i)
                 [] now = "stop" -> IF job.last THEN Stop(s) ELSE s
                 [] now = "fresh" -> IF makes /\ s.next <= MaxId THEN Fresh(s) ELSE s
                 [] now = "archive" -> Archive(s, i)
       /\ fresh' = IF now = "fresh" /\ makes /\ s.next <= MaxId THEN fresh \cup {s.next} ELSE fresh
       /\ job' = IF job.step = 4 THEN None ELSE [job EXCEPT !.step = @ + 1]
    /\ UNCHANGED <<sent, typed, lasts, crashes>>

LoadStep ==
    /\ job.kind = "load"
    /\ s' = IF job.step = 1 THEN Aside(s, job.id) ELSE Restore(s, job.id)
    /\ job' = IF job.step = 2 THEN None ELSE [job EXCEPT !.step = 2]
    /\ UNCHANGED <<sent, typed, fresh, lasts, crashes>>

\* The server goes: no turn outlives it, and the act it was in is begun again, judged by what is stored now.
Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ s' = [s EXCEPT !.turn = {}]
    /\ job' = IF Idle \/ (job.kind = "close" /\ job.id \notin s.open) \/ (job.kind = "load" /\ job.id \notin s.arch)
              THEN None ELSE Begun(job.kind, job.id)
    /\ UNCHANGED <<sent, typed, fresh, lasts>>

Next == Make \/ Drain \/ CloseStep \/ LoadStep \/ Crash \/ \E i \in Ids : Send(i) \/ AskClose(i) \/ AskLoad(i)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ s.open \subseteq Ids /\ s.arch \subseteq Ids /\ s.open \cap s.arch = {} /\ s.turn \subseteq Ids
    /\ \A i \in Ids : s.q[i] \in 0..MaxQueue
    /\ \A i \in s.open \cup s.arch : i < s.next

\* An AI always has a session: mail for it has where to go, its tab has what to show.
AlwaysOne == s.open # {}

\* A close of the last session makes one, however often it is cut short.
OneFreshEach == Cardinality(fresh) <= lasts

\* Every prompt the person gave was sent, waits, or is said in the conversation.
NothingLost == \A i \in Ids : typed[i] = sent[i] + s.q[i] + s.said[i]

\* An archived session does nothing: no turn runs in it and nothing waits to open one.
ArchivedIsStill == \A i \in s.arch : i \notin s.turn /\ s.q[i] = 0

\* A close that was done is not undone but by a load, and the other way round.
Undone == [][\A i \in s.arch : i \notin s'.arch => job.kind = "load" /\ job.id = i]_vars
=============================================================================
