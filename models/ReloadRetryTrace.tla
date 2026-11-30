--------------------------- MODULE ReloadRetryTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real                 *)
(* nexus::ReloadAttempts is a behaviour of ReloadRetry.tla.                *)
(*                                                                         *)
(* tests/model/reload_walk.cpp drives it with a seeded random walk,        *)
(* standing in for the installs, the checks (the folder watcher and the    *)
(* retry timer) and each try's outcome, with a clock that moves by steps   *)
(* drawn from the seed, and writes ReloadRetryTraceData.tla beside this    *)
(* module. Each record is the step (op: install, try, skip or end; the     *)
(* install's revision and marker; the outcome) and the state after it.     *)
(* A check the code finds not due (skip) changes nothing.                  *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, ReloadRetryTraceData

CONSTANTS Revisions, MaxInstalls, MaxAttempts

VARIABLES installed, installs, rev, marker, st, attempts, l

A == INSTANCE ReloadRetry

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches(k) ==
    LET s == Trace[k] IN
    /\ installed = [rev |-> s.irev, marker |-> s.imarker]
    /\ rev = s.rev
    /\ marker = s.marker
    /\ st = s.st
    /\ attempts = s.attempts

TraceMatches == Matches(l)

Step(s) ==
    CASE s.op = "install" -> A!Install(s.irev)
      [] s.op = "try"     -> A!Try
      [] s.op = "skip"    -> UNCHANGED <<installed, installs, rev, marker, st, attempts>>
      [] s.op = "end"     -> A!End(s.outcome)
      [] OTHER            -> FALSE

traceVars == <<installed, installs, rev, marker, st, attempts, l>>

TraceInit == l = 1 /\ A!Init

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == A!TypeOK
Bounded == A!Bounded
GivesUpOnlyAtMax == A!GivesUpOnlyAtMax
SettledStays == A!SettledStays

=============================================================================
