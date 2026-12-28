------------------------- MODULE HarnessUpdateTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real harness update    *)
(* code (src/server/harness_update.h: the book, the check, the update and  *)
(* its way back, over a fake machine) and the server's use of it (a step   *)
(* asked at each look, quiet only with no turn open on the harness, the    *)
(* program pinned to its real file while a step runs) is a behaviour of    *)
(* HarnessUpdate.tla. The trace is written by                              *)
(* tests/server/harness_update_walk.cpp as HarnessUpdateTraceData.tla      *)
(* beside this module; it starts once the server has read the version      *)
(* installed (a harness's first step). Each record names the step and the  *)
(* state after it: the world's (the clock, the newest version, the version *)
(* installed, each AI's open turn by the version it runs, the version each  *)
(* version's file holds) and the book's                                    *)
(* (its phase, the target, the last check, the refused versions, the hold, *)
(* whether the harness installs beside running turns,                      *)
(* the too-old start, the version before the update). Each step is the     *)
(* spec's, by the branch that ends in the code's state; a step that no     *)
(* branch of the spec takes there is a deadlock. TraceMatches holds on     *)
(* every state, and the model's invariants are checked on the trace.       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, HarnessUpdateTraceData

VARIABLES now, latest, installed, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen, keep, turns,
          disk, installs, cut, early, i

H == INSTANCE HarnessUpdate WITH MaxVersion <- TraceMaxVersion, Initial <- TraceInitial, Breaks <- TraceBreaks,
                                 Ceiling <- TraceCeiling, Interval <- TraceInterval, MaxTime <- TraceMaxTime,
                                 AIs <- TraceAIs, CanCheck <- TraceCanCheck, PersonPin <- TracePersonPin,
                                 Beside <- TraceBeside, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "tick"    -> H!Tick
      [] r.op = "publish" -> H!Publish
      [] r.op = "refused" -> H!RefusedOld
      [] r.op = "start"   -> H!Start(r.ai)
      [] r.op = "end"     -> H!End(r.ai)
      [] r.op = "check"   -> H!Check
      [] r.op = "look"    -> H!Look
      [] r.op = "checked" -> H!Checked
      [] r.op = "begin"   -> H!Begin
      [] r.op = "begin-beside" -> H!BeginBeside
      [] r.op = "install" -> H!Install
      [] r.op = "canary"  -> H!Canary
      [] OTHER            -> FALSE

\* The state is the code's in record r.
Is(r) ==
    /\ now = r.now /\ latest = r.latest /\ installed = r.installed /\ phase = r.phase /\ target = r.target
    /\ lastCheck = r.lastCheck /\ never = r.never /\ refused = r.refused /\ held = r.held /\ tooOld = r.tooOld
    /\ tooOldSeen = r.tooOldSeen /\ keep = r.keep /\ turns = r.turns /\ disk = r.disk

\* The same, of the state after a step.
IsNext(r) ==
    /\ now' = r.now /\ latest' = r.latest /\ installed' = r.installed /\ phase' = r.phase /\ target' = r.target
    /\ lastCheck' = r.lastCheck /\ never' = r.never /\ refused' = r.refused /\ held' = r.held /\ tooOld' = r.tooOld
    /\ tooOldSeen' = r.tooOldSeen /\ keep' = r.keep /\ turns' = r.turns /\ disk' = r.disk

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<now, latest, installed, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen, keep, turns,
               disk, installs, cut, early, i>>

TraceInit == H!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ IsNext(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == H!TypeOK
NeverCut == H!NeverCut
NoBreakerKept == H!NoBreakerKept
TurnsOnGood == H!TurnsOnGood
BrokenOnce == H!BrokenOnce
NotEarly == H!NotEarly
UnderCeiling == H!UnderCeiling
PinHolds == H!PinHolds
TurnBinaryUnchanged == H!TurnBinaryUnchanged
=============================================================================
