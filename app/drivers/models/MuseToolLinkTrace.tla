-------------------------- MODULE MuseToolLinkTrace --------------------------
(***************************************************************************)
(* TLC checks that a trace of the real ToolLink (app/drivers/tool_link.h)  *)
(* is a behaviour of MuseToolLink.tla. app/drivers/tests/tool_link_walk.cpp*)
(* writes it. The seam: the walk plays Muse, with conn, hq and dq its own  *)
(* ledgers of what the code's lines said, and a turn on a host whose link  *)
(* is down (sessions.cpp, held by tests/tool_link_test.cpp).               *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, MuseToolLinkTraceData

VARIABLES conn, link, tries, asked, hq, dq, note, untold, steps, i

M == INSTANCE MuseToolLink WITH Limit <- 2, MaxSteps <- TraceMaxSteps, MaxQueue <- 3, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "forfeit" -> M!Forfeit
      [] r.op = "take"    -> M!Take(r.outcome)
      [] r.op = "read"    -> M!Read
      [] r.op = "turn"    -> M!TurnReplaces
      [] r.op = "tells"   -> M!Tells
      [] OTHER            -> FALSE

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ conn = r.conn /\ link = r.link /\ tries = r.tries /\ asked = r.asked /\ note = r.note
             /\ dq = r.dq /\ Len(hq) = r.hq

traceVars == <<conn, link, tries, asked, hq, dq, note, untold, steps, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

Known == M!Known
Told == M!Told
=============================================================================
