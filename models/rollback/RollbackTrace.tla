--------------------------- MODULE RollbackTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real store-reader    *)
(* and rollback code (src/store/store.cpp, src/server/builds.cpp) is a     *)
(* behaviour of Rollback.tla with Bug = "none".                            *)
(*                                                                         *)
(* tests/server/rollback_walk.cpp writes RollbackTraceData.tla beside this *)
(* module: Trace, one record per step:                                     *)
(*   op:  the step taken ("init", "switch", "rollback", "srv_open",        *)
(*        "srv_write", "srv_compact", "srv_stop")                          *)
(*   b:   target build (1..3, or 0)                                        *)
(*   and after the step what the builds and the store show:                *)
(*     curBuild, prevBuild, srvUp, maxReader, baseEntries, openFailed.     *)
(*                                                                         *)
(* As in PlacementTrace.tla, the trace is accepted when some behaviour     *)
(* reaches its last record (TraceUnfinished violated), and rejected when   *)
(* none does (TLC finishes with no error). Every Rollback invariant holds  *)
(* on every state along the way.                                           *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, RollbackTraceData

VARIABLES
    curBuild, prevBuild, srvUp, maxReader, baseEntries, unknownChgRec, appendedTail, openFailed, buildOps, l

Unbounded == 1000000

S == INSTANCE Rollback WITH
    AllowedBuilds <- {1, 2, 3},
    MaxBuildOps <- Unbounded,
    Bug <- "none"

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches(k) ==
    LET r == Trace[k] IN
    /\ curBuild = r.curBuild
    /\ prevBuild = r.prevBuild
    /\ srvUp = r.srvUp
    /\ maxReader = r.maxReader
    /\ baseEntries = r.baseEntries
    /\ openFailed = r.openFailed

TraceMatches == Matches(l)
TraceUnfinished == l < Len(Trace)

Step(r) ==
    CASE r.op = "switch" -> S!SwitchBuild(r.b)
      [] r.op = "rollback" -> S!RollbackBuild
      [] r.op = "srv_open" -> S!SrvOpen
      [] r.op = "srv_write" -> S!SrvWrite
      [] r.op = "srv_compact" -> S!SrvCompact
      [] r.op = "srv_stop" -> S!SrvStop
      [] OTHER -> FALSE

traceVars == <<curBuild, prevBuild, srvUp, maxReader, baseEntries, unknownChgRec, appendedTail, openFailed, buildOps, l>>

TraceInit == l = 1 /\ S!Init /\ TraceMatches

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])
    /\ TraceMatches'

Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
CurAlwaysReadsStore == S!CurAlwaysReadsStore
RollbackReadable == S!RollbackReadable
=============================================================================
