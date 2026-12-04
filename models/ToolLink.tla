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
\* A connection can also end with no notice (Close): the harness's MCP client or its `nc` goes away while the harness runs
\* on. The driver hears it as the end of its side of the socket (eof; project_tools.serve_connection, ToolLink.closed),
\* and when no connection is left open (conn is closed) brings the tools back the way the harness has: one that is told
\* to reconnect (Tell: Muse) is told at once; any other (Codex, Grok, Antigravity, which have no request that restarts
\* one MCP server inside a running process) has the link held down, and the next turn's host is a new one. Before
\* 2026-12-03 the driver passed that end over in silence (WToolLinkSilent: Known rejects it), and a host kept or parked
\* between turns carried the dead connection into every later turn. A harness that cannot be told has its own side's
\* drop held down the same way.
\*
\* Bound to the code by drivers/rpc/tool_link_walk.py (ToolLinkTrace.tla).
EXTENDS Naturals, Sequences

CONSTANTS Limit, MaxSteps, MaxQueue, Tell

VARIABLES
    conn,   \* Muse's connection to the tools: "up" or "closed"
    link,   \* the driver's view (ToolLink.state): "up", "reconnecting" or "down"
    tries,  \* refused reconnects since the link was last up (ToolLink.tries)
    asked,  \* reconnect requests written, the number of the latest (ToolLink.asked)
    hq,     \* Muse to the driver, in order: forfeits and answers, each answer with its request's number
    dq,     \* the driver to Muse, in order: reconnect requests, by number
    eof,    \* the harness ended a connection, and the driver has not heard it yet (its side of the socket)
    steps   \* harness steps taken (bounds the state space)

vars == <<conn, link, tries, asked, hq, dq, eof, steps>>

Init == conn = "up" /\ link = "up" /\ tries = 0 /\ asked = 0 /\ hq = <<>> /\ dq = <<>> /\ eof = FALSE /\ steps = 0

Tick == steps < MaxSteps /\ steps' = steps + 1
Room(q) == Len(q) < MaxQueue

\* Muse forfeits the server: a call passed its deadline. It ends the connection and says so.
Forfeit ==
    /\ Tell /\ Tick /\ conn = "up" /\ ~eof /\ Room(hq)
    /\ conn' = "closed" /\ eof' = TRUE /\ hq' = Append(hq, [kind |-> "forfeit", ok |-> FALSE, n |-> 0])
    /\ UNCHANGED <<link, tries, asked, dq>>

\* The harness ends its connection and says nothing (Codex, Grok and Antigravity never say; Muse may not).
Close ==
    /\ Tick /\ conn = "up" /\ ~eof
    /\ conn' = "closed" /\ eof' = TRUE
    /\ UNCHANGED <<link, tries, asked, hq, dq>>

\* The driver writes reconnect request number asked + 1.
Ask == asked' = asked + 1 /\ dq' = Append(dq, asked + 1)

\* The driver's side of the connection ends with an error (project_tools.serve): it logs the cause and asks Muse to
\* reconnect (ToolLink.dropped).
Drop ==
    /\ Tick /\ conn = "up" /\ link # "down" /\ Room(dq)
    /\ conn' = "closed"
    /\ IF Tell THEN link' = "reconnecting" /\ Ask ELSE link' = "down" /\ UNCHANGED <<asked, dq>>
    /\ UNCHANGED <<tries, hq, eof>>

\* Muse takes the driver's next reconnect: a server that is up answers reconnected false ("up"); a closed one is
\* restarted ("restart"), or the restart fails and the request is refused ("refuse").
Take(outcome) ==
    /\ dq # <<>> /\ Room(hq)
    /\ dq' = Tail(dq)
    /\ LET a(ok) == [kind |-> "answer", ok |-> ok, n |-> Head(dq)] IN
       CASE outcome = "up"      -> conn = "up" /\ hq' = Append(hq, a(TRUE)) /\ UNCHANGED conn
         [] outcome = "restart" -> conn = "closed" /\ conn' = "up" /\ hq' = Append(hq, a(TRUE))
         [] OTHER               -> conn = "closed" /\ hq' = Append(hq, a(FALSE)) /\ UNCHANGED conn
    /\ UNCHANGED <<link, tries, asked, eof, steps>>

Takes == \E outcome \in {"up", "restart", "refuse"} : Take(outcome)

Harness == Forfeit \/ Close \/ Drop \/ Takes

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
    /\ UNCHANGED <<conn, eof, steps>>

\* The driver hears a connection end (ToolLink.closed). With none left open, the tools are gone: a harness that is told to
\* reconnect is told, again if a reconnect was in flight (its answer may speak of the connection that just ended); any
\* other's link is held down for the next turn's new host. Another connection still open (Muse restarted one before
\* the old one's end was heard), or a link already down, is no news. (TLC found the first draft, which passed the end
\* over while a reconnect was in flight, wrong: that reconnect's answer put the link up over the closed connection.)
Hear ==
    /\ eof /\ eof' = FALSE
    /\ IF conn = "closed" /\ link # "down"
       THEN IF Tell THEN Room(dq) /\ link' = "reconnecting" /\ Ask ELSE link' = "down" /\ UNCHANGED <<asked, dq>>
       ELSE UNCHANGED <<link, asked, dq>>
    /\ UNCHANGED <<conn, tries, hq, steps>>

\* A turn starts on a host whose link is down (Turn.run, ToolLink.replace): the host is ended and a new one started,
\* with a new connection; nothing of the old one's lines is read again.
TurnReplaces ==
    /\ link = "down"
    /\ conn' = "up" /\ link' = "up" /\ tries' = 0 /\ asked' = 0 /\ hq' = <<>> /\ dq' = <<>> /\ eof' = FALSE
    /\ UNCHANGED steps

Driver == Read \/ Hear \/ TurnReplaces

Next == Harness \/ Driver

\* The driver reads what comes, Muse takes what is asked, and a turn comes again (the person or a wake).
Spec == Init /\ [][Next]_vars /\ WF_vars(Read) /\ WF_vars(Hear) /\ WF_vars(Takes) /\ WF_vars(TurnReplaces)

\* The spec's safety part, which a finite trace can meet (ToolLinkTrace.tla).
SafeSpec == Init /\ [][Next]_vars

TypeOK ==
    /\ conn \in {"up", "closed"} /\ link \in {"up", "reconnecting", "down"} /\ tries \in 0..Limit /\ asked \in Nat
    /\ Len(hq) <= MaxQueue /\ Len(dq) <= MaxQueue /\ eof \in BOOLEAN /\ steps \in 0..MaxSteps

\* Once every line both ways is read, the driver knows: its link is up exactly when Muse's connection is, and it is
\* never left waiting on a reconnect no one will answer.
Quiet == hq = <<>> /\ dq = <<>> /\ ~eof
Known == Quiet => (link = "up" <=> conn = "up") /\ link # "reconnecting"

\* No turn is left on tools that are down: a closed connection comes back, by a reconnect or by a new host.
Recovers == [](conn = "closed" => <>(conn = "up"))

\* Reversed witness: the driver before ToolLink.tla, which read past every forfeit and never asked for a reconnect, and
\* let its own side's drop pass silently.
ReadDeaf ==
    /\ hq # <<>> /\ hq' = Tail(hq)
    /\ UNCHANGED <<conn, link, tries, asked, dq, eof, steps>>
DropDeaf ==
    /\ Tick /\ conn = "up"
    /\ conn' = "closed"
    /\ UNCHANGED <<link, tries, asked, hq, dq, eof>>
HearDeaf == eof /\ eof' = FALSE /\ UNCHANGED <<conn, link, tries, asked, hq, dq, steps>>
DeafSpec == Init /\ [][Forfeit \/ DropDeaf \/ Takes \/ ReadDeaf \/ HearDeaf]_vars

\* Reversed witness: the driver before 2026-12-03, which handled a forfeit and its own drop but passed over the end of
\* a connection the harness closed with no notice: the link says up over a closed connection, turn after turn.
SilentSpec == Init /\ [][Harness \/ Read \/ HearDeaf \/ TurnReplaces]_vars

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
    /\ UNCHANGED <<conn, eof, steps>>
StaleSpec == Init /\ [][Harness \/ ReadStale \/ Hear \/ TurnReplaces]_vars
=============================================================================
