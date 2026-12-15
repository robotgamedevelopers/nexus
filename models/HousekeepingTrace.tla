--------------------------- MODULE HousekeepingTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real                 *)
(* nexus::housekeeping::Run and Schedule is a behaviour of                 *)
(* Housekeeping.tla.                                                       *)
(*                                                                         *)
(* tests/model/housekeeping_walk.cpp drives them with a seeded random walk *)
(* over an in-memory Fs that stands in for the disk, the processes and git:*)
(* six directories (a build tree, a cache past its size, nexus's temporary *)
(* directory, a clone, a source tree, all under the managed roots, and a   *)
(* build tree outside them), processes starting and stopping in them,      *)
(* files written, a clock, commits nobody pushed, rebuilds and a disk      *)
(* filling, and the server stopping (its run cut) and starting again under *)
(* a test harness or not. It writes HousekeepingTraceData.tla beside this  *)
(* module: each                                                            *)
(* record is the step (op, its directory, reason, dry, the quiet ones      *)
(* after time passed) and the state after it, the world's as the walk      *)
(* knows it and the run's as the code reports it.                          *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets, TLC, HousekeepingTraceData

CONSTANTS Dirs, Kind, Managed, ClonesRemove, AIWritable

VARIABLES gone, busy, quiet, dirty, phase, pending, dry, low, last, up, scheduled, why, stops, l

A == INSTANCE Housekeeping

TraceDirs == {"b", "c", "t", "g", "s", "o"}
TraceKind == [d \in TraceDirs |-> CASE d = "b" -> "build" [] d = "c" -> "cache" [] d = "t" -> "temp"
                                    [] d = "g" -> "clone" [] d = "s" -> "source" [] OTHER -> "build"]
TraceManaged == [d \in TraceDirs |-> d # "o"]
\* The walk's clone g is under its host root (housekeeping_walk.cpp settings.hostRoots): not one an AI may write.
TraceAIWritable == [d \in TraceDirs |-> FALSE]

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Set(s) == [d \in Dirs |-> d \in s]

Matches(k) ==
    LET s == Trace[k] IN
    /\ gone = s.gone
    /\ busy = Set(s.busy)
    /\ quiet = Set(s.quiet)
    /\ dirty = Set(s.dirty)
    /\ phase = s.phase
    /\ pending = s.pending
    /\ dry = s.dry
    /\ low = s.low
    /\ last = [d |-> s.ld, what |-> s.lw]
    /\ up = s.up
    /\ scheduled = s.sc

TraceMatches == Matches(l)

Step(s) ==
    CASE s.op = "use"    -> A!Use(s.d)
      [] s.op = "leave"  -> A!Leave(s.d)
      [] s.op = "touch"  -> A!Touch(s.d)
      [] s.op = "age"    -> A!Age(Set(s.q))
      [] s.op = "tick"   -> UNCHANGED <<gone, busy, quiet, dirty, phase, pending, dry, low, last, up, scheduled, why,
                                       stops>>
      [] s.op = "dirty"  -> A!Dirty(s.d)
      [] s.op = "clean"  -> A!Clean(s.d)
      [] s.op = "remake" -> A!Remake(s.d)
      [] s.op = "fill"   -> A!Fill
      [] s.op = "start"  -> A!Start(s.r, s.b)
      [] s.op = "scan"   -> A!Scan
      [] s.op = "claim"  -> A!Claim(s.d)
      [] s.op = "finish" -> A!Finish
      [] s.op = "stop"   -> A!Stop
      [] s.op = "up"     -> A!Up(s.sc)
      [] OTHER           -> FALSE

traceVars == <<gone, busy, quiet, dirty, phase, pending, dry, low, last, up, scheduled, why, stops, l>>

\* The walk's first server is scheduled or not as the trace's first record says.
TraceInit == l = 1 /\ A!Init /\ scheduled = Trace[1].sc

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == A!TypeOK
NothingOutside == A!NothingOutside
NeverSource == A!NeverSource
RemovesOnlySafe == A!RemovesOnlySafe
DryRemovesNothing == A!DryRemovesNothing
RemovalSaid == A!RemovalSaid
NoRunWithoutServer == A!NoRunWithoutServer
UnscheduledAsksOnly == A!UnscheduledAsksOnly
KeepsAIClones == A!KeepsAIClones

=============================================================================
