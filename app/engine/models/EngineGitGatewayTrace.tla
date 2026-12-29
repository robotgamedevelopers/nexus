------------------------ MODULE EngineGitGatewayTrace ------------------------
(* tests/engine_git_gateway_walk.cpp: GitGateway and GitGrant over real sockets, seen from each connection's far end:
   whether it is open, and who has spoken on it. What is not over is told apart by how many the server is busy with. *)
EXTENDS EngineGitGateway, EngineGitGatewayTraceData, TLC

VARIABLE cursor
\* The loop starts what may start as it goes: a line of the walk is one step of its own, then every Start there is.
Step(e) ==
    CASE e.op = "come" -> Come(e.conn)
      [] e.op = "name" -> Name(e.conn, e.ai)
      [] e.op = "stranger" -> Stranger(e.conn, TRUE)
      [] e.op = "junk" -> Stranger(e.conn, FALSE)
      [] e.op = "start" -> Start(e.ai)
      [] e.op = "refuse" -> Refuse(e.conn)
      [] e.op = "run" -> Run(e.conn)
      [] e.op = "end" -> End(e.conn)
      [] e.op = "stop" -> Stop(e.ai)
      [] e.op = "resume" -> Resume(e.ai)
      [] OTHER -> FALSE
TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) ELSE UNCHANGED <<cursor, vars>>
TraceSpec == TraceInit /\ [][TraceNext]_<<cursor, vars>>
Matches ==
    LET e == Trace[cursor] IN
    e.seen => /\ \A c \in DOMAIN e.open : e.open[c] = (state[c] \notin {"none", "over"}) /\ e.said[c] = said[c]
              /\ e.busy = Cardinality({c \in Conns : state[c] \in {"deciding", "running"}})
=============================================================================
