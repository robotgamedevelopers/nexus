----------------------------- MODULE MuseToolLink -----------------------------
(***************************************************************************)
(* Muse's connection to its nexus tools across the life of its host        *)
(* (app/drivers/tool_link.h; sessions.cpp replace_host_without_tools and   *)
(* take_tool_note), after v1's models/ToolLink.tla.                        *)
(*                                                                         *)
(* Muse forfeits the tool server when a call passes its own limit: it ends *)
(* the connection, says so, and reconnects only when told. conn is the     *)
(* truth, Muse's; link is nexus's view. nexus asks for a reconnect on a    *)
(* forfeit, again after a refusal up to Limit times, and then holds the    *)
(* link down; the next turn ends the host and starts a new one. Requests   *)
(* are numbered, and only the answer to the latest counts (with forfeits   *)
(* alone, whose lines come in order, there is never an older one: it is    *)
(* there for v1's Close and Drop, when they come). The AI is told once,    *)
(* with the next tool result it is given.                                  *)
(*                                                                         *)
(* Kept out, as the code has none of it: a connection that ends with no    *)
(* notice, and one nexus's own side ends (v1's Close, Hear and Drop); a    *)
(* host that exits (its next one has a new link); a turn of Muse's own,    *)
(* which puts the replacement off to the turn after; a host that lost its  *)
(* tools before its first turn, which runs that turn first; a request Muse *)
(* never answers (45 s, then as down: Recovers assumes an answer); other   *)
(* servers and sessions, which have requests of their own; and a note      *)
(* whose result reached nobody.                                            *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS Limit, MaxSteps, MaxQueue, Fault

VARIABLES
    conn,    \* Muse's connection to the tools: "up" or "closed"
    link,    \* "up", "reconnecting" or "down"
    tries,   \* refused reconnects since the link was last up
    asked,   \* the number of the latest request
    hq,      \* Muse to nexus, in order: forfeits and answers, each answer with its request's number
    dq,      \* nexus to Muse, in order: requests, by number
    note,    \* what the AI is to be told: "none", "reconnected", "new-host"
    untold,  \* history: a connection dropped, and the AI has not been told since
    steps    \* forfeits so far (bounds the state space)

vars == <<conn, link, tries, asked, hq, dq, note, untold, steps>>

Init == /\ conn = "up" /\ link = "up" /\ tries = 0 /\ asked = 0 /\ hq = <<>> /\ dq = <<>> /\ note = "none"
        /\ untold = FALSE /\ steps = 0

Room(q) == Len(q) < MaxQueue

Forfeit ==
    /\ steps < MaxSteps /\ steps' = steps + 1 /\ conn = "up" /\ Room(hq)
    /\ conn' = "closed" /\ untold' = TRUE /\ hq' = Append(hq, [kind |-> "forfeit", ok |-> FALSE, n |-> 0])
    /\ UNCHANGED <<link, tries, asked, dq, note>>

\* Muse takes the next request: a server that is up is "up"; a closed one is restarted, or the request is refused.
Take(outcome) ==
    /\ dq # <<>> /\ Room(hq) /\ dq' = Tail(dq)
    /\ LET a(ok) == [kind |-> "answer", ok |-> ok, n |-> Head(dq)] IN
       CASE outcome = "up"      -> conn = "up" /\ hq' = Append(hq, a(TRUE)) /\ UNCHANGED conn
         [] outcome = "restart" -> conn = "closed" /\ conn' = "up" /\ hq' = Append(hq, a(TRUE))
         [] OTHER               -> conn = "closed" /\ hq' = Append(hq, a(FALSE)) /\ UNCHANGED conn
    /\ UNCHANGED <<link, tries, asked, note, untold, steps>>

Takes == \E outcome \in {"up", "restart", "refuse"} : Take(outcome)

Ask == asked' = asked + 1 /\ dq' = Append(dq, asked + 1)

Read ==
    /\ hq # <<>> /\ hq' = Tail(hq)
    /\ LET m == Head(hq) IN
       CASE m.kind = "forfeit" /\ Fault = "deaf" -> UNCHANGED <<link, tries, asked, dq, note>>
         [] m.kind = "forfeit" -> Room(dq) /\ link' = "reconnecting" /\ Ask /\ UNCHANGED <<tries, note>>
         [] link # "reconnecting" \/ m.n # asked -> UNCHANGED <<link, tries, asked, dq, note>>
         [] m.ok -> link' = "up" /\ tries' = 0 /\ note' = (IF Fault = "untold" THEN note ELSE "reconnected") /\ UNCHANGED <<asked, dq>>
         [] tries < Limit -> Room(dq) /\ tries' = tries + 1 /\ Ask /\ UNCHANGED <<link, note>>
         [] OTHER -> link' = "down" /\ UNCHANGED <<tries, asked, dq, note>>
    /\ UNCHANGED <<conn, untold, steps>>

\* A turn starts on a host whose link is down: a new host, a new connection.
TurnReplaces ==
    /\ link = "down"
    /\ conn' = "up" /\ link' = "up" /\ tries' = 0 /\ asked' = 0 /\ hq' = <<>> /\ dq' = <<>> /\ note' = "new-host"
    /\ UNCHANGED <<untold, steps>>

\* The AI calls a tool, which needs the connection, and its result has the note.
Tells ==
    /\ conn = "up" /\ note # "none" /\ note' = "none" /\ untold' = FALSE
    /\ UNCHANGED <<conn, link, tries, asked, hq, dq, steps>>

Next == Forfeit \/ Takes \/ Read \/ TurnReplaces \/ Tells

SafeSpec == Init /\ [][Next]_vars
Spec == SafeSpec /\ WF_vars(Read) /\ WF_vars(Takes) /\ WF_vars(TurnReplaces)

TypeOK ==
    /\ conn \in {"up", "closed"} /\ link \in {"up", "reconnecting", "down"} /\ tries \in 0..Limit /\ asked \in Nat
    /\ Len(hq) <= MaxQueue /\ Len(dq) <= MaxQueue /\ note \in {"none", "reconnected", "new-host"}

Quiet == hq = <<>> /\ dq = <<>>
\* Once every line both ways is read, the link is up exactly when the connection is, and waits for nothing.
Known == Quiet => (link = "up" <=> conn = "up") /\ link # "reconnecting"
\* Tools that dropped and came back are never passed over in silence.
Told == Quiet /\ link = "up" /\ untold => note # "none"
\* A closed connection comes back, by a reconnect or a new host.
Recovers == [](conn = "closed" => <>(conn = "up"))
=============================================================================
