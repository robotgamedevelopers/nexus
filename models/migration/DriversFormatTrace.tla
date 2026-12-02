------------------------ MODULE DriversFormatTrace ------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real switches        *)
(* (src/server/builds.cpp: `builds current`, install's checkSwitch then    *)
(* current, `builds back`) and of the drivers file as it is written is a   *)
(* behaviour of DriversFormat.tla with Bug = "none".                       *)
(*                                                                         *)
(* tests/server/drivers_walk.cpp writes DriversFormatTraceData.tla beside  *)
(* this module: Trace, one record per step:                                *)
(*   op:  "init", "current", "install", "back", "write", or a switch the   *)
(*        code refused: "refused_current", "refused_install",              *)
(*        "refused_back"                                                   *)
(*   b:   the build asked for (1: no launcher, 2: this one; 0 none)        *)
(*   and after the step what the disk holds: cur and prev (the pointer,    *)
(*   0 none), and drivers (the newest launcher format a line of the file   *)
(*   needs, by build_manifest.h launcherNeeds; 1 with no file).            *)
(*                                                                         *)
(* A refused switch must be one the model refuses too, and leave all as it *)
(* was. The trace is accepted when some behaviour reaches its last record  *)
(* (TraceUnfinished violated), and rejected when none does (TLC finishes   *)
(* with no error). CurStartsDrivers holds on every state along the way.    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, DriversFormatTraceData

VARIABLES cur, prev, drivers, ops, l

S == INSTANCE DriversFormat WITH
    Starts <- (1 :> 1 @@ 2 :> 2),
    MaxOps <- 1000000,
    Bug <- "none"

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches(k) ==
    LET r == Trace[k] IN
    /\ cur = r.cur
    /\ prev = r.prev
    /\ drivers = r.drivers

TraceMatches == Matches(l)
TraceUnfinished == l < Len(Trace)

model == <<cur, prev, drivers, ops>>

\* A switch the code refused: the model refuses it too (Current and Back not enabled), and nothing changes.
RefusedCurrent(b) == /\ b # cur /\ ~S!Startable(b) /\ UNCHANGED model
RefusedBack == /\ (prev = 0 \/ ~S!Startable(prev)) /\ UNCHANGED model

Step(r) ==
    CASE r.op = "current" -> S!Current(r.b)
      [] r.op = "install" -> S!Current(r.b)
      [] r.op = "back" -> S!Back
      [] r.op = "write" -> \E n \in S!Needs : S!Write(n)
      [] r.op = "refused_current" -> RefusedCurrent(r.b)
      [] r.op = "refused_install" -> RefusedCurrent(r.b)
      [] r.op = "refused_back" -> RefusedBack
      [] OTHER -> FALSE

traceVars == <<cur, prev, drivers, ops, l>>

TraceInit == l = 1 /\ S!Init /\ TraceMatches

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])
    /\ TraceMatches'

Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
CurStartsDrivers == S!CurStartsDrivers
=============================================================================
