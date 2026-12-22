----------------------------- MODULE JobSweepTrace -----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real sweeper          *)
(* (app/broker/ssh_job_sweep.h JobSweeper over the real jobs::OwnedLedger) *)
(* is a behaviour of JobSweep.tla. The trace is written by                 *)
(* app/tests/ssh_job_sweep_walk.cpp as JobSweepTraceData.tla, beside this  *)
(* module. Each record names the step and the state after it;              *)
(* TraceMatches requires the spec's to equal the code's. The model's       *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - the machines: the walk answers each ask, with the job's truth (which  *)
(*   it keeps: job) or no answer; a dead ask's answer is anything;         *)
(* - the AI: it opens and ends turns (turn, turns: the walk's truth),      *)
(*   declares jobs through the ledger's nexus_ssh hook, and releases them  *)
(*   (its own wait, or nexus_own release);                                 *)
(* - the ledger's store: a release it refuses (ok FALSE) is the walk's;    *)
(* - time: the walk's clock, moved to a sweep's due time ("due") or short  *)
(*   of it ("early": the code must not sweep, a stutter);                  *)
(* - a stale answer: one to an ask a kick replaced ("stale": a stutter).   *)
(* Each declaration is named by its slot (the walk maps own ids to slots); *)
(* held, the ask order (fresh, order), todo and the ask are read off the   *)
(* code and the ledger; wait is read in units of the code's Every.         *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, JobSweepTraceData

VARIABLES held, job, fresh, order, phase, todo, unreached, ask, wait, before, quiet, turn, turns, wrong, i

M == INSTANCE JobSweep WITH Decls <- TraceDecls, Hosts <- TraceHosts, HostOf <- TraceHostOf, Most <- TraceMost,
                            Every <- TraceEvery, Longest <- TraceLongest, MaxTurns <- TraceMaxTurns, Fault <- "none"

ASSUME Len(Trace) >= 1

mvars == <<held, job, fresh, order, phase, todo, unreached, ask, wait, before, quiet, turn, turns, wrong>>

Step(r) ==
    CASE r.op = "turnstart"  -> M!TurnStart
      [] r.op = "turnend"    -> M!TurnEnd
      [] r.op = "due"        -> M!Due
      [] r.op = "answer"     -> M!Answer(r.says, r.ok)
      [] r.op = "declare"    -> M!Declare(r.d)
      [] r.op = "ownrelease" -> M!OwnRelease(r.d)
      [] r.op = "jobends"    -> M!JobEnds(r.d) /\ job' = r.job
      [] r.op = "early"      -> UNCHANGED mvars
      [] r.op = "stale"      -> UNCHANGED mvars
      [] OTHER               -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ held = r.held /\ job = r.job /\ fresh = r.fresh /\ order = r.order /\ phase = r.phase
             /\ todo = r.todo /\ unreached = r.unreached /\ ask = r.ask /\ wait = r.wait /\ before = r.before
             /\ quiet = r.quiet /\ turn = r.turn /\ turns = r.turns /\ wrong = r.wrong

traceVars == <<held, job, fresh, order, phase, todo, unreached, ask, wait, before, quiet, turn, turns, wrong, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its invariants, checked on the trace.
JobSweepSpec == M!Spec
TypeOK == M!TypeOK
NeverReleasesRunning == M!NeverReleasesRunning
OrderIsHeld == M!OrderIsHeld
AskOfHeld == M!AskOfHeld
Backoff == M!Backoff
=============================================================================
