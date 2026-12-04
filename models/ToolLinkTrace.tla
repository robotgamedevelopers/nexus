--------------------------- MODULE ToolLinkTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real rpc driver's      *)
(* handling of the AI's connection to its Nexus tools                      *)
(* (drivers/rpc/nexus_rpc/tool_link.py ToolLink; driver.py Rpc.read) is a  *)
(* behaviour of ToolLink.tla. The trace is written by                      *)
(* drivers/rpc/tool_link_walk.py as ToolLinkTraceData.tla beside this      *)
(* module. Each record names the step and the state after it;             *)
(* TraceMatches requires the spec's to equal the code's, and a step the    *)
(* spec cannot take is a deadlock. The model's invariants are checked on   *)
(* the trace.                                                              *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - Muse: the walk keeps whether its connection is up, writes its         *)
(*   forfeits and its answers to the driver's reconnects, as Muse 1.4.25's *)
(*   MSP schema gives them; hq is its ledger of lines not yet read, dq of  *)
(*   the requests the code wrote that Muse has not taken;                  *)
(* - a drop on the driver's side: the walk calls ToolLink.dropped, as      *)
(*   project_tools.serve does when its side of the connection fails;      *)
(* - a connection the harness ends (Close, and the one a forfeit ends):    *)
(*   the walk keeps it as ended until it lets the driver hear it (eof),    *)
(*   then runs the real project_tools.serve_connection to its end;         *)
(* - the harness: an odd seed walks Muse (TraceTell), an even one Grok;    *)
(* - a turn on a host whose link is down: the walk asks ToolLink.replace,  *)
(*   then starts a new link and Rpc, as driver.Turn.run does.              *)
(* The driver's state (link, tries, asked) is read off the real ToolLink.  *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, ToolLinkTraceData

VARIABLES conn, link, tries, asked, hq, dq, eof, steps, i

M == INSTANCE ToolLink WITH Limit <- TraceLimit, MaxSteps <- TraceMaxSteps, MaxQueue <- TraceMaxQueue, Tell <- TraceTell

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "forfeit" -> M!Forfeit
      [] r.op = "close"   -> M!Close
      [] r.op = "hear"    -> M!Hear
      [] r.op = "drop"    -> M!Drop
      [] r.op = "take"    -> M!Take(r.outcome)
      [] r.op = "read"    -> M!Read
      [] r.op = "turn"    -> M!TurnReplaces
      [] OTHER            -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ conn = r.conn /\ link = r.link /\ tries = r.tries /\ asked = r.asked /\ hq = r.hq /\ dq = r.dq
             /\ eof = r.eof /\ steps = r.steps

traceVars == <<conn, link, tries, asked, hq, dq, eof, steps, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its invariants, checked on the trace.
ToolLinkSpec == M!SafeSpec
TypeOK == M!TypeOK
Known == M!Known
=============================================================================
