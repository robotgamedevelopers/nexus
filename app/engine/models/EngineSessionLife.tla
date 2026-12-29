------------------------- MODULE EngineSessionLife -------------------------
(* The life of one AI's sessions (app/engine/session_life.cpp): the person
   makes one, whose AI is sent an opening prompt, closes one, which archives
   it, and loads one back (v1.0.80's
   models/SessionLife.tla, on v2's order of steps). Each act is taken from a
   durable queue and done step by step, each step stored by itself; when the
   server goes in the middle, the act is done again from its start.

   What a crash does to the store itself is the store's own model; here every
   step is durable once taken.

   Fault selects a broken variant for the reversed witnesses:
     "bare"   an AI's last session is archived before a fresh one is made
     "again"  an act done again makes a fresh session again
     "silent" the prompts that waited in a closed session are not said
     "drop"   another AI's mail that waited goes with the closed session
     "asis"   a close leaves the session's driver and queue as they are
     "early"  a close whose session is archived already is not done again
     "twice"  a request for a new session done again sends its opening again
     "once"   mail handed on opens its turn only in the run that moved it *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS MaxId, MaxQueue, MaxTyped, MaxMail, MaxCrashes, Fault

VARIABLES
    s,        \* what is stored: a record of
              \*   open, arch   the open and the archived sessions
              \*   listed       those the windows and the cursor have
              \*   turn, down   those with a turn open, and those a crash left down until the person prompts, their AI stopped
              \*   q            each session's queue, oldest first: "p" the person's prompt, "m" another AI's mail
              \*   said         how many prompts a notice lists
              \*   stopped      the person stopped the AI
              \*   next         the id the next session made gets
    job,      \* the act being done: its kind ("none"), session, step, whether it began with the AI's last session, and
              \* whether this run of it moved mail
    typed,    \* ghost: the person's prompts given
    mail,     \* ghost: the mail given
    fresh,    \* ghost: the sessions made by closes
    opens,    \* ghost: the openings each session was sent
    lasts,    \* ghost: the closes of an AI's last session
    crashes   \* ghost: how often the server went

vars == <<s, job, typed, mail, fresh, opens, lasts, crashes>>

Ids == 1..MaxId
None == [kind |-> "none", id |-> 0, step |-> 0, last |-> FALSE, moved |-> FALSE]
Start == [open |-> {1}, arch |-> {}, listed |-> {1}, turn |-> {}, down |-> {}, q |-> [i \in Ids |-> <<>>],
          said |-> [i \in Ids |-> 0], stopped |-> FALSE, next |-> 2, sent |-> [p |-> 0, m |-> 0]]

Only(q, k) == SelectSeq(q, LAMBDA e : e = k)
Count(q, k) == Len(Only(q, k))
Sum(f) == LET S[n \in 0..MaxId] == IF n = 0 THEN 0 ELSE S[n - 1] + f[n] IN S[MaxId]

\* The oldest of the queue opens a turn when none is open and nothing holds the session. `sent` is a ghost.
Drains(x, i) ==
    IF i \in x.turn \/ i \in x.down \/ x.stopped \/ x.q[i] = <<>> THEN x
    ELSE [x EXCEPT !.turn = @ \cup {i}, !.q[i] = Tail(@), !.sent[Head(x.q[i])] = @ + 1]

Heir(x, i) == IF x.open \ {i} = {} THEN 0 ELSE CHOOSE h \in x.open \ {i} : \A o \in x.open \ {i} : h <= o

\* set_aside_session: the driver ended, the person's prompts that waited listed, other AIs' mail handed on.
Aside(x, i) ==
    LET h == Heir(x, i)
        moved == IF Fault = "drop" THEN <<>> ELSE Only(x.q[i], "m")
        y == [x EXCEPT !.turn = @ \ {i}, !.down = @ \ {i}, !.said[i] = @ + (IF Fault = "silent" THEN 0 ELSE Count(x.q[i], "p")),
                       !.q = [k \in Ids |-> IF k = i THEN <<>> ELSE IF k = h THEN x.q[k] \o moved ELSE x.q[k]]]
    IN IF Fault = "asis" \/ h = 0 THEN x ELSE y
\* Then what the session that stays was handed opens its turn there.
Hand(x, i) == IF Heir(x, i) = 0 THEN x ELSE Drains(x, Heir(x, i))
Fresh(x) == [x EXCEPT !.open = @ \cup {x.next}, !.listed = @ \cup {x.next}, !.next = @ + 1]
Archive(x, i) == [x EXCEPT !.open = @ \ {i}, !.arch = @ \cup {i}]
Unlist(x, i) == [x EXCEPT !.listed = @ \ {i}]
Restore(x, i) == [x EXCEPT !.open = @ \cup {i}, !.arch = @ \ {i}]
List(x, i) == [x EXCEPT !.listed = @ \cup {i}]
IsLast(x, i) == x.open \ {i} = {}

\* What the person's stop held goes, in every session.
All(x) == LET d == {k \in x.open : Drains(x, k) # x}
              n(e) == Cardinality({k \in d : Head(x.q[k]) = e})
          IN [x EXCEPT !.turn = @ \cup d, !.q = [k \in Ids |-> IF k \in d THEN Tail(x.q[k]) ELSE x.q[k]],
                       !.sent = [p |-> @.p + n("p"), m |-> @.m + n("m")]]

\* The whole of an act, for the walk, which sees the store only once an act is done.
Closed(x, i) == LET y == IF IsLast(x, i) THEN Fresh([x EXCEPT !.stopped = TRUE]) ELSE x
                IN Unlist(Archive(Hand(Aside(y, i), i), i), i)
\* A new session, its opening prompt its first turn. It is the person's, and ends the AI's stop.
Opened(x, i) ==
    LET y == [x EXCEPT !.turn = @ \cup {i}, !.stopped = FALSE, !.sent["p"] = @ + 1]
    IN IF x.stopped THEN All(y) ELSE y
Made(x) == Opened(Fresh(x), x.next)
Loaded(x, i) == IF i \in x.arch THEN List(Restore(x, i), i) ELSE x

Init ==
    /\ s = Start /\ job = None /\ typed = 0 /\ mail = 0
    /\ fresh = {} /\ opens = [i \in Ids |-> 0] /\ lasts = 0 /\ crashes = 0

Idle == job.kind = "none"

\* The request keeps the ID it was given in the step that makes the session, so that done again it makes no second one.
AskNew ==
    /\ Idle /\ s.next <= MaxId
    /\ job' = [None EXCEPT !.kind = "new", !.step = 1]
    /\ UNCHANGED <<s, typed, mail, fresh, opens, lasts, crashes>>
NewStep ==
    /\ job.kind = "new"
    /\ \/ /\ job.step = 1
          /\ s' = Fresh(s) /\ job' = [job EXCEPT !.step = 2, !.id = s.next]
          /\ UNCHANGED <<typed, opens>>
       \/ /\ job.step = 2
          /\ IF opens[job.id] = 0 \/ Fault = "twice"
             THEN s' = Opened(s, job.id) /\ typed' = typed + 1 /\ opens' = [opens EXCEPT ![job.id] = @ + 1]
             ELSE UNCHANGED <<s, typed, opens>>
          /\ job' = [job EXCEPT !.step = 3]
       \/ /\ job.step = 3 /\ job' = None /\ UNCHANGED <<s, typed, opens>>
    /\ UNCHANGED <<mail, fresh, lasts, crashes>>

\* The person's prompt goes behind what waits, or, when it ends the AI's stop, ahead of it; the oldest opens a turn when
\* none is open. What a crash held in this session goes, and what the stop held goes in every session.
Sent(x, i) ==
    LET y == [x EXCEPT !.q[i] = IF x.stopped THEN <<"p">> \o @ ELSE Append(@, "p"), !.stopped = FALSE, !.down = @ \ {i}]
    IN IF x.stopped THEN All(y) ELSE Drains(y, i)
Send(i) ==
    /\ Idle /\ i \in s.open /\ Len(s.q[i]) < MaxQueue /\ typed < MaxTyped
    /\ s' = Sent(s, i) /\ typed' = typed + 1
    /\ UNCHANGED <<job, mail, fresh, opens, lasts, crashes>>

\* Another AI's message handed to a session at work: it waits for the turn's end.
Mailed(x, i) == [x EXCEPT !.q[i] = Append(@, "m")]
Mail(i) ==
    /\ Idle /\ i \in s.turn /\ Len(s.q[i]) < MaxQueue /\ mail < MaxMail
    /\ s' = Mailed(s, i) /\ mail' = mail + 1
    /\ UNCHANGED <<job, typed, fresh, opens, lasts, crashes>>

Begun(kind, i) == [kind |-> kind, id |-> i, step |-> 1, last |-> kind = "close" /\ IsLast(s, i),
                    moved |-> FALSE]
AskClose(i) ==
    /\ Idle /\ i \in s.open /\ (IsLast(s, i) => s.next <= MaxId)
    /\ job' = Begun("close", i)
    /\ lasts' = lasts + (IF IsLast(s, i) THEN 1 ELSE 0)
    /\ UNCHANGED <<s, typed, mail, fresh, opens, crashes>>
AskLoad(i) ==
    /\ Idle /\ i \in s.arch
    /\ job' = Begun("load", i)
    /\ UNCHANGED <<s, typed, mail, fresh, opens, lasts, crashes>>

\* The steps of a close, in order; one that is not the AI's last session's has no stop and no fresh session.
CloseStep ==
    /\ job.kind = "close"
    /\ LET i == job.id
           makes == job.last \/ (Fault = "again" /\ lasts > 0)
           order == IF Fault = "bare" THEN <<"stop", "aside", "hand", "archive", "fresh", "unlist">>
                    ELSE <<"stop", "fresh", "aside", "hand", "archive", "unlist">>
           now == order[job.step]
       IN
       /\ s' = CASE now = "stop" -> IF job.last THEN [s EXCEPT !.stopped = TRUE] ELSE s
                 [] now = "fresh" -> IF makes /\ s.next <= MaxId THEN Fresh(s) ELSE s
                 [] now = "aside" -> Aside(s, i)
                 [] now = "hand" -> IF Fault = "once" /\ ~job.moved THEN s ELSE Hand(s, i)
                 [] now = "archive" -> Archive(s, i)
                 [] now = "unlist" -> Unlist(s, i)
       /\ fresh' = IF now = "fresh" /\ makes /\ s.next <= MaxId THEN fresh \cup {s.next} ELSE fresh
       /\ job' = IF job.step = 6 THEN None
                 ELSE [job EXCEPT !.step = @ + 1, !.moved = @ \/ (now = "aside" /\ Count(s.q[i], "m") # 0)]
    /\ UNCHANGED <<typed, mail, opens, lasts, crashes>>

LoadStep ==
    /\ job.kind = "load"
    /\ s' = IF job.step = 1 THEN Restore(s, job.id) ELSE List(s, job.id)
    /\ job' = IF job.step = 2 THEN None ELSE [job EXCEPT !.step = 2]
    /\ UNCHANGED <<typed, mail, fresh, opens, lasts, crashes>>

\* The server goes: no turn outlives it. A session cut in one is told to go on (recovery.h), which is a turn again, ahead of
\* what waits; while the person has the AI stopped it is down until they prompt. The act the server was in is begun again,
\* judged by what is stored now.
Restarted(x) == IF x.stopped THEN [x EXCEPT !.turn = {}, !.down = @ \cup x.turn] ELSE x
Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ s' = Restarted(s)
    /\ job' = IF job.kind = "new" THEN [job EXCEPT !.step = IF job.id = 0 THEN 1 ELSE 2]
              ELSE IF Idle \/ (Fault = "early" /\ job.id \notin s.open) THEN None ELSE Begun(job.kind, job.id)
    /\ UNCHANGED <<typed, mail, fresh, opens, lasts>>

Next == AskNew \/ NewStep \/ CloseStep \/ LoadStep \/ Crash \/ \E i \in Ids : Send(i) \/ Mail(i) \/ AskClose(i) \/ AskLoad(i)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ s.open \subseteq Ids /\ s.arch \subseteq Ids /\ s.open \cap s.arch = {} /\ s.turn \subseteq Ids
    /\ s.listed \subseteq Ids /\ s.down \subseteq Ids
    /\ \A i \in s.open \cup s.arch : i < s.next

\* An AI always has a session: mail for it has where to go, its tab has what to show.
AlwaysOne == s.open # {}

\* A close of the last session makes one, however often it is cut short.
OneFreshEach == Cardinality(fresh) <= lasts

\* A session made for the person is sent its opening once, however often the request is cut short.
OpenedOnce == \A i \in Ids : opens[i] <= 1

\* Every prompt the person gave was sent, waits, or is said in the conversation; mail was sent or waits.
NothingLost ==
    /\ typed = s.sent["p"] + Sum([i \in Ids |-> Count(s.q[i], "p") + s.said[i]])
    /\ mail = s.sent["m"] + Sum([i \in Ids |-> Count(s.q[i], "m")])

\* An archived session does nothing: no turn runs in it and nothing waits to open one.
ArchivedIsStill == \A i \in s.arch : i \notin s.turn /\ s.q[i] = <<>>

\* Nothing waits in a session that could take it.
NothingStuck == Idle /\ ~s.stopped => \A i \in s.open : s.q[i] # <<>> => i \in s.turn \cup s.down

\* Once an act is done, what is shown is what is open.
ShownIsOpen == Idle => s.listed = s.open

\* A close that was done is not undone but by a load.
StaysClosed == [][\A i \in s.arch : i \notin s'.arch => job.kind = "load" /\ job.id = i]_vars
=============================================================================
