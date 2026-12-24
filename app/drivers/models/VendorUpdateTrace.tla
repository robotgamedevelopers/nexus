------------------------- MODULE VendorUpdateTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real vendor update     *)
(* code (app/drivers/vendor_update.h: the book, the look, the check, the   *)
(* update and its way back, the recovery after a stop, over a fake         *)
(* machine) and the server's use of it (a step asked at each look, quiet   *)
(* only with no turn open on the harness, the program pinned while a step  *)
(* runs and after a stop in the middle of one) is a behaviour of           *)
(* VendorUpdate.tla. The trace is written by                               *)
(* app/drivers/tests/vendor_update_walk.cpp as VendorUpdateTraceData.tla.  *)
(* Each record names the step and the state after it: the world's (the     *)
(* clock, the newest version, the version installed, each AI's open turn   *)
(* by the version it runs) and the book's (whether its version was read,   *)
(* its phase, the target, the last check, the refused versions, the hold,  *)
(* the too-old start, the version before the step, the last outcome). Each *)
(* step is the spec's, by the branch that ends in the code's state; a step *)
(* that no branch of the spec takes there is a deadlock. The model's       *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run: the    *)
(* vendor (its versions, its check's answer, its updater, which may fail   *)
(* or leave a broken link), the canary's verdict (the versions in Breaks   *)
(* stop an AI), the AIs' turns, and the stop (the walk drops the book in   *)
(* the middle of a step and reads its text back, the machine as it was at  *)
(* that moment).                                                           *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, VendorUpdateTraceData

VARIABLES now, latest, installed, known, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen, keep,
          outcome, crashes, turns, installs, cut, early, onDisk, i

H == INSTANCE VendorUpdate WITH MaxVersion <- TraceMaxVersion, Initial <- TraceInitial, Breaks <- TraceBreaks,
                                Ceiling <- TraceCeiling, Interval <- TraceInterval, MaxTime <- TraceMaxTime,
                                AIs <- TraceAIs, CanCheck <- TraceCanCheck, PersonPin <- TracePersonPin,
                                MaxCrashes <- TraceMaxCrashes, Beside <- TraceBeside,
                                Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "tick"    -> H!Tick
      [] r.op = "publish" -> H!Publish
      [] r.op = "refused" -> H!RefusedOld
      [] r.op = "start"   -> H!Start(r.ai)
      [] r.op = "end"     -> H!End(r.ai)
      [] r.op = "first"   -> H!FirstLook
      [] r.op = "check"   -> H!Check
      [] r.op = "look"    -> H!Look
      [] r.op = "checked" -> H!Checked
      [] r.op = "begin"   -> H!Begin
      [] r.op = "install" -> H!Install
      [] r.op = "canary"  -> H!Canary
      [] r.op = "crash"   -> H!Crash
      [] r.op = "resume"  -> H!ResumeBegin
      [] r.op = "recover" -> H!Recover
      [] OTHER            -> FALSE

\* The state is the code's in record r.
Is(r) ==
    /\ now = r.now /\ latest = r.latest /\ installed = r.installed /\ known = r.known /\ phase = r.phase
    /\ target = r.target /\ lastCheck = r.lastCheck /\ never = r.never /\ refused = r.refused /\ held = r.held
    /\ tooOld = r.tooOld /\ tooOldSeen = r.tooOldSeen /\ keep = r.keep /\ outcome = r.outcome /\ turns = r.turns

\* The same, of the state after a step.
IsNext(r) ==
    /\ now' = r.now /\ latest' = r.latest /\ installed' = r.installed /\ known' = r.known /\ phase' = r.phase
    /\ target' = r.target /\ lastCheck' = r.lastCheck /\ never' = r.never /\ refused' = r.refused /\ held' = r.held
    /\ tooOld' = r.tooOld /\ tooOldSeen' = r.tooOldSeen /\ keep' = r.keep /\ outcome' = r.outcome
    /\ turns' = r.turns

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<now, latest, installed, known, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen, keep,
               outcome, crashes, turns, installs, cut, early, onDisk, i>>

TraceInit == H!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ IsNext(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == H!TypeOK
NeverCut == H!NeverCut
NoBreakerKept == H!NoBreakerKept
AlwaysAVersion == H!AlwaysAVersion
TurnsOnGood == H!TurnsOnGood
BrokenOnce == H!BrokenOnce
NotEarly == H!NotEarly
UnderCeiling == H!UnderCeiling
PinHolds == H!PinHolds
ReadFirst == H!ReadFirst
TurnsKeepTheirFile == H!TurnsKeepTheirFile
=============================================================================
