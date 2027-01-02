----------------------------- MODULE HealthLook -----------------------------
\* The health check's looks at the AIs' directories, off the server's loop (src/server/ai_health.h Looks), bound to the
\* code by HealthLookTrace.tla over tests/model/health_look_walk.cpp.
\*
\* A look opens an AI's directory, and the open may never return: macOS holds every new access to a volume while any
\* program's privacy dialog for it waits for a person (Studio, 2027-01-01: on the server's own loop, that open kept the
\* server from answering for ten minutes). So nothing here assumes that a look comes back: Return has no fairness.
\* A place is one AI's one directory.
\*
\* The rules this checks:
\*   Answered   every look asked for is answered, whether or not it ever comes back (witness: one waited for)
\*   OneLook    at most one look is out for a place, however often it is asked for (witness: another is started)
\*   BackTold   a look that comes back after it was answered without is told, so its AI is checked again (witness: not)
\*   FoundTrue  an answer that says what was found comes from a look that came back
EXTENDS Naturals, FiniteSets

CONSTANTS Places, Fault        \* Fault: "none", or a reversed witness: "pile", "wait", "silent"

VARIABLES look,         \* "none"; "waiting": out, its check waits for it; "stuck": out, its check answered without it
          threads,      \* the looks out (each a thread)
          done,         \* the look came back and is not collected
          late,         \* its deadline has passed
          early,        \* asked for while one was out: answered at the next serve
          owed,         \* a check waits for an answer
          answer,       \* the last serve's answers: "no", "found" or "timeout"
          back          \* the places the last serve told had come back

vars == <<look, threads, done, late, early, owed, answer, back>>

None == [p \in Places |-> "no"]

TypeOK == /\ look \in [Places -> {"none", "waiting", "stuck"}]
          /\ threads \in [Places -> 0..2]
          /\ done \in [Places -> BOOLEAN] /\ late \in [Places -> BOOLEAN]
          /\ early \in [Places -> BOOLEAN] /\ owed \in [Places -> BOOLEAN]
          /\ answer \in [Places -> {"no", "found", "timeout"}]
          /\ back \in SUBSET Places

Init == /\ look = [p \in Places |-> "none"]
        /\ threads = [p \in Places |-> 0]
        /\ done = [p \in Places |-> FALSE] /\ late = [p \in Places |-> FALSE]
        /\ early = [p \in Places |-> FALSE] /\ owed = [p \in Places |-> FALSE]
        /\ answer = None /\ back = {}

\* A check asks for a look (Looks::start). `owed` may hold already: the AI was taken out and put back while one ran.
Start(p) ==
    /\ ~early[p] /\ threads[p] < 2
    /\ owed' = [owed EXCEPT ![p] = TRUE]
    /\ IF look[p] = "none" \/ Fault = "pile"
       THEN /\ look' = [look EXCEPT ![p] = "waiting"]
            /\ threads' = [threads EXCEPT ![p] = @ + 1]
            /\ late' = [late EXCEPT ![p] = FALSE]
            /\ UNCHANGED early
       ELSE /\ look' = [look EXCEPT ![p] = "stuck"]
            /\ early' = [early EXCEPT ![p] = TRUE]
            /\ UNCHANGED <<threads, late>>
    /\ answer' = None /\ back' = {}
    /\ UNCHANGED done

\* The open returns: the world's step, which may never come.
Return(p) ==
    /\ look[p] # "none" /\ ~done[p]
    /\ done' = [done EXCEPT ![p] = TRUE]
    /\ answer' = None /\ back' = {}
    /\ UNCHANGED <<look, threads, late, early, owed>>

\* Time passes the deadlines of `s`.
Late(s) ==
    /\ s # {} /\ \A p \in s : look[p] = "waiting" /\ ~late[p]
    /\ late' = [p \in Places |-> late[p] \/ p \in s]
    /\ answer' = None /\ back' = {}
    /\ UNCHANGED <<look, threads, done, early, owed>>

\* One pass of the server's loop (Looks::serve). It never waits for a look.
Collected(p) == look[p] # "none" /\ done[p]
Expired(p) == look[p] = "waiting" /\ ~done[p] /\ late[p] /\ Fault # "wait"
Serve ==
    /\ answer' = [p \in Places |-> IF early[p] THEN "timeout"
                                   ELSE IF look[p] = "waiting" /\ done[p] THEN "found"
                                   ELSE IF Expired(p) THEN "timeout" ELSE "no"]
    /\ back' = IF Fault = "silent" THEN {} ELSE {p \in Places : look[p] = "stuck" /\ done[p]}
    /\ owed' = [p \in Places |-> owed[p] /\ answer'[p] = "no"]
    /\ look' = [p \in Places |-> IF Collected(p) THEN "none" ELSE IF Expired(p) THEN "stuck" ELSE look[p]]
    /\ threads' = [p \in Places |-> IF Collected(p) THEN threads[p] - 1 ELSE threads[p]]
    /\ done' = [p \in Places |-> FALSE]
    /\ late' = [p \in Places |-> late[p] /\ look'[p] = "waiting"]
    /\ early' = [p \in Places |-> FALSE]

Next == \/ \E p \in Places : Start(p) \/ Return(p) \/ Late({p})
        \/ Serve

\* The loop goes round and time passes; nothing promises that a look comes back.
Spec == Init /\ [][Next]_vars /\ WF_vars(Serve) /\ \A p \in Places : WF_vars(Late({p}))

OneLook == \A p \in Places : threads[p] <= 1
\* A check is owed an answer only while one can still come: its look is out within its deadline, or refused and told next.
OwedHasSource == \A p \in Places : owed[p] => look[p] = "waiting" \/ early[p]
BackTold == [][\A p \in Places : look[p] = "stuck" /\ look'[p] = "none" => p \in back']_vars
FoundTrue == [][\A p \in Places : answer'[p] = "found" => look[p] = "waiting" /\ done[p]]_vars
Answered == \A p \in Places : owed[p] ~> ~owed[p]
=============================================================================
