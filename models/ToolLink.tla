------------------------------ MODULE ToolLink ------------------------------
\* The AI's connection to its Nexus tools across the life of a harness's host (drivers/rpc/nexus_rpc/tool_link.py;
\* driver.Rpc.read, driver.Turn.run, project_tools.serve).
\*
\* A harness reaches the tools through one stdio MCP server, `nc -U` to the driver's socket. Muse 1.4.25 forfeits that
\* server when a call passes its per-call deadline (or its framing breaks): it ends the connection, writes an
\* mcpServer/forfeited notice, and reconnects only when its holder sends mcpServer/reconnect, which it answers with
\* reconnected true (restarted) or false (it was up), or refuses. The driver's own side can end the connection too, on
\* an error of its own. On 2026-12-01 the driver read no forfeit: the connection stayed closed while sub-agents kept the
\* host from turn to turn, and every tool call failed for hours (WToolLinkDeaf: Known rejects it).
\*
\* conn is the truth, Muse's; link is the driver's view. The driver asks for a reconnect on a forfeit or a drop of its
\* own, asks again after a refusal up to Limit times, and then holds the link down; the next turn on the host ends it and
\* starts a new one (TurnReplaces), whose connection is new. Requests are numbered (their JSON-RPC ids), and only the
\* answer to the latest counts: an older one was overtaken by a forfeit or drop since (WToolLinkStale: Known rejects a
\* driver that takes any answer).
\*
\* Bound to the code by drivers/rpc/tool_link_walk.py (ToolLinkTrace.tla).
EXTENDS Naturals, Sequences

CONSTANTS Limit, MaxSteps, MaxQueue

VARIABLES
    conn,   \* Muse's connection to the tools: "up" or "closed"
    link,   \* the driver's view (ToolLink.state): "up", "reconnecting" or "down"
    tries,  \* refused reconnects since the link was last up (ToolLink.tries)
    asked,  \* reconnect requests written, the number of the latest (ToolLink.asked)
    hq,     \* Muse to the driver, in order: forfeits and answers, each answer with its request's number
    dq,     \* the driver to Muse, in order: reconnect requests, by number
    steps   \* harness steps taken (bounds the state space)

vars == <<conn, link, tries, asked, hq, dq, steps>>

Init == conn = "up" /\ link = "up" /\ tries = 0 /\ asked = 0 /\ hq = <<>> /\ dq = <<>> /\ steps = 0

Tick == steps < MaxSteps /\ steps' = steps + 1
Room(q) == Len(q) < MaxQueue

\* Muse forfeits the server: a call passed its deadline. It ends the connection and says so.
Forfeit ==
    /\ Tick /\ conn = "up" /\ Room(hq)
    /\ conn' = "closed" /\ hq' = Append(hq, [kind |-> "forfeit", ok |-> FALSE, n |-> 0])
    /\ UNCHANGED <<link, tries, asked, dq>>

\* The driver writes reconnect request number asked + 1.
Ask == asked' = asked + 1 /\ dq' = Append(dq, asked + 1)

\* The driver's side of the connection ends with an error (project_tools.serve): it logs the cause and asks Muse to
\* reconnect (ToolLink.dropped).
Drop ==
    /\ Tick /\ conn = "up" /\ link # "down" /\ Room(dq)
    /\ conn' = "closed" /\ link' = "reconnecting" /\ Ask
    /\ UNCHANGED <<tries, hq>>

\* Muse takes the driver's next reconnect: a server that is up answers reconnected false ("up"); a closed one is
\* restarted ("restart"), or the restart fails and the request is refused ("refuse").
Take(outcome) ==
    /\ dq # <<>> /\ Room(hq)
    /\ dq' = Tail(dq)
    /\ LET a(ok) == [kind |-> "answer", ok |-> ok, n |-> Head(dq)] IN
       CASE outcome = "up"      -> conn = "up" /\ hq' = Append(hq, a(TRUE)) /\ UNCHANGED conn
         [] outcome = "restart" -> conn = "closed" /\ conn' = "up" /\ hq' = Append(hq, a(TRUE))
         [] OTHER               -> conn = "closed" /\ hq' = Append(hq, a(FALSE)) /\ UNCHANGED conn
    /\ UNCHANGED <<link, tries, asked, steps>>

Takes == \E outcome \in {"up", "restart", "refuse"} : Take(outcome)

Harness == Forfeit \/ Drop \/ Takes

\* The driver reads Muse's next line (Rpc.read): a forfeit is asked to reconnect; the answer to the latest request puts
\* the link up, or, refused, is asked again up to Limit times, then the link is down; an older answer is passed over.
Read ==
    /\ hq # <<>>
    /\ hq' = Tail(hq)
    /\ LET m == Head(hq) IN
       CASE m.kind = "forfeit" ->
                Room(dq) /\ link' = "reconnecting" /\ Ask /\ UNCHANGED tries
         [] m.n # asked -> UNCHANGED <<link, tries, asked, dq>>
         [] m.ok -> link' = "up" /\ tries' = 0 /\ UNCHANGED <<asked, dq>>
         [] tries < Limit -> Room(dq) /\ tries' = tries + 1 /\ Ask /\ UNCHANGED link
         [] OTHER -> link' = "down" /\ UNCHANGED <<tries, asked, dq>>
    /\ UNCHANGED <<conn, steps>>

\* A turn starts on a host whose link is down (Turn.run, ToolLink.replace): the host is ended and a new one started,
\* with a new connection; nothing of the old one's lines is read again.
TurnReplaces ==
    /\ link = "down"
    /\ conn' = "up" /\ link' = "up" /\ tries' = 0 /\ asked' = 0 /\ hq' = <<>> /\ dq' = <<>>
    /\ UNCHANGED steps

Driver == Read \/ TurnReplaces

Next == Harness \/ Driver

\* The driver reads what comes, Muse takes what is asked, and a turn comes again (the person or a wake).
Spec == Init /\ [][Next]_vars /\ WF_vars(Read) /\ WF_vars(Takes) /\ WF_vars(TurnReplaces)

\* The spec's safety part, which a finite trace can meet (ToolLinkTrace.tla).
SafeSpec == Init /\ [][Next]_vars

TypeOK ==
    /\ conn \in {"up", "closed"} /\ link \in {"up", "reconnecting", "down"} /\ tries \in 0..Limit /\ asked \in Nat
    /\ Len(hq) <= MaxQueue /\ Len(dq) <= MaxQueue /\ steps \in 0..MaxSteps

\* Once every line both ways is read, the driver knows: its link is up exactly when Muse's connection is, and it is
\* never left waiting on a reconnect no one will answer.
Quiet == hq = <<>> /\ dq = <<>>
Known == Quiet => (link = "up" <=> conn = "up") /\ link # "reconnecting"

\* No turn is left on tools that are down: a closed connection comes back, by a reconnect or by a new host.
Recovers == [](conn = "closed" => <>(conn = "up"))

\* Reversed witness: the driver before ToolLink.tla, which read past every forfeit and never asked for a reconnect, and
\* let its own side's drop pass silently.
ReadDeaf ==
    /\ hq # <<>> /\ hq' = Tail(hq)
    /\ UNCHANGED <<conn, link, tries, asked, dq, steps>>
DropDeaf ==
    /\ Tick /\ conn = "up"
    /\ conn' = "closed"
    /\ UNCHANGED <<link, tries, asked, hq, dq>>
DeafSpec == Init /\ [][Forfeit \/ DropDeaf \/ Takes \/ ReadDeaf]_vars

\* Reversed witness: a driver that takes any answer as the latest while it waits on a reconnect (and passes over an
\* answer when it waits on none), so an older request's answer puts the link up after a newer drop closed the
\* connection, and the newer request's refusal is then passed over.
ReadStale ==
    /\ hq # <<>>
    /\ hq' = Tail(hq)
    /\ LET m == Head(hq) IN
       CASE m.kind = "forfeit" ->
                Room(dq) /\ link' = "reconnecting" /\ Ask /\ UNCHANGED tries
         [] link # "reconnecting" -> UNCHANGED <<link, tries, asked, dq>>
         [] m.ok -> link' = "up" /\ tries' = 0 /\ UNCHANGED <<asked, dq>>
         [] tries < Limit -> Room(dq) /\ tries' = tries + 1 /\ Ask /\ UNCHANGED link
         [] OTHER -> link' = "down" /\ UNCHANGED <<tries, asked, dq>>
    /\ UNCHANGED <<conn, steps>>
StaleSpec == Init /\ [][Harness \/ ReadStale \/ TurnReplaces]_vars
=============================================================================
