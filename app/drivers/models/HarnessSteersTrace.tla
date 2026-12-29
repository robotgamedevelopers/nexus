-------------------------- MODULE HarnessSteersTrace --------------------------
(***************************************************************************)
(* TLC checks that a trace of the real DriverSessionManager and its        *)
(* adapter is a behaviour of HarnessSteers.tla. app/drivers/tests/         *)
(* harness_steers_walk.cpp writes it as HarnessSteersTraceData, for Codex, *)
(* Grok or Muse: each record names the step and the code's own state after *)
(* it. The seam: the process host stands in for the harness, and a line it *)
(* has "written" is given to the code at the step that reads it.           *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, HarnessSteersTraceData

VARIABLES n, k, open, ends, runs, flight, due, back, waits, queue, pipe, given, unsure, hurt, i

M == INSTANCE HarnessSteers WITH MaxMail <- TraceMaxMail, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "mail"    -> M!MailComes
      [] r.op = "takes"   -> M!HarnessTakes(r.m)
      [] r.op = "refuses" -> M!HarnessRefuses(r.m)
      [] r.op = "ends"    -> M!HarnessEnds
      [] r.op = "readend" -> M!ReadEnd
      [] r.op = "readans" -> M!ReadAnswer
      [] r.op = "giveup"  -> M!GiveUp
      [] OTHER            -> FALSE

SetOf(s) == {s[j] : j \in 1..Len(s)}

\* The code's state after record i - 1. given is what reached the harness: a steer it took, or a prompt;
\* held is what the driver still holds in the open turn (pending_steers + untaken_steers), not yet acked by the harness.
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ open = r.open /\ ends = r.ends /\ queue = r.queue /\ given = r.given
             /\ r.held = (flight \cup SetOf(back) \cup SetOf(waits))
             /\ (open => k = r.turn)

traceVars == <<n, k, open, ends, runs, flight, due, back, waits, queue, pipe, given, unsure, hurt, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

NothingLost == M!NothingLost
GivenOnce == M!GivenOnce
RestIsEmpty == M!RestIsEmpty
EndWaitsForAnswers == M!EndWaitsForAnswers
=============================================================================
