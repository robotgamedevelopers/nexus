--------------------------- MODULE AppLinkHeardTrace ---------------------------
(* A trace of the real LinkHeard over a real WindowSync and ServerSync (AppLinkHeardTraceData.tla, written by      *)
(* app/sync/tests/link_heard_walk.cpp) is a behaviour of AppLinkHeard.tla. A unit of time is 1000 ms. Each record  *)
(* names the step and what the code said after it. A step the model cannot take is a deadlock.                      *)
EXTENDS Naturals, Sequences, AppLinkHeardTraceData

VARIABLES alive, inbox, waited, paused, out, gap, silent, asked, lost, well, dead, i

M == INSTANCE AppLinkHeard WITH Ask <- 3, Quiet <- 6, Gap <- 1, Reply <- 1, Max <- 8, Fault <- "none"

Step(op) ==
    CASE op = "time"  -> M!Time
      [] op = "pause" -> M!Pause
      [] op = "frame" -> M!Frame
      [] op = "serve" -> M!Serve(FALSE)
      [] op = "say"   -> M!Serve(TRUE)
      [] op = "die"   -> M!Die
      [] op = "go on" -> M!GoOn
      [] OTHER        -> FALSE

traceVars == <<alive, inbox, waited, paused, out, gap, silent, asked, lost, well, dead, i>>
TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i].op) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

Matches == i > 1 => LET r == Trace[i - 1] IN lost = r.lost /\ asked = r.asked /\ silent = r.silent
TypeOK == M!TypeOK
NeverFalse == M!NeverFalse
Found == M!Found
=============================================================================
