--------------------------- MODULE AppCatalogAskTrace ---------------------------
(* A trace of the C++ session manager with a Codex driver (AppCatalogAskTraceData.tla, written by              *)
(* app/drivers/tests/catalog_ask_walk.cpp) is a behaviour of AppCatalogAsk.tla. The walk plays Codex and its    *)
(* list. Each record names the step, and after it: the questions nexus has asked, whether one is on its way to  *)
(* Codex, and the catalog the manager keeps. A step the model cannot take is a deadlock.                       *)
EXTENDS Naturals, Sequences, AppCatalogAskTraceData

VARIABLES gen, up, round, open, asks, seen, rows, inbox, told, wire, erred, known, i

M == INSTANCE AppCatalogAsk WITH Pages <- 3, MaxDrivers <- Len(Trace), Fault <- "none"

Step(op) ==
    CASE op = "start"       -> M!Start(FALSE)
      [] op = "start round" -> M!Start(TRUE)
      [] op = "page"        -> M!Answer(TRUE)
      [] op = "error"       -> M!Answer(FALSE)
      [] op = "again"       -> M!Again
      [] op = "read"        -> M!Read
      [] op = "die"         -> M!Die
      [] OTHER              -> FALSE

traceVars == <<gen, up, round, open, asks, seen, rows, inbox, told, wire, erred, known, i>>
TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i].op) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

Matches == i > 1 => LET r == Trace[i - 1] IN asks = r.asks /\ (inbox # <<>>) = r.waiting /\ known = r.known
KnownWhole == M!KnownWhole
Learned == M!Learned
AsksEnd == M!AsksEnd
=============================================================================
