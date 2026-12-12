------------------------ MODULE DeviceKeyMigrationTrace ------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of keepDeviceKey              *)
(* (src/link/device_key_store.h) is a behaviour of DeviceKeyMigration.tla. *)
(* The trace is written by tests/model/device_key_walk.cpp (a seeded       *)
(* random walk over the real code, with a fake Keychain, key file and      *)
(* crypto) as DeviceKeyMigrationTraceData.tla beside this module. Each     *)
(* record names the step and the state after it: the file's key, the       *)
(* store's, whether the store is unlocked, and every key a pass has given; *)
(* a done names the key it gave, an add whether it said yes. Each step is *)
(* the spec's, by the branch that ends in the code's state; a step that no *)
(* branch takes there is a deadlock.                                       *)
(*                                                                         *)
(* The seam: the walk plays the world (the app ending, the Keychain        *)
(* locking, an add lost or refused, a file that will not go); the code    *)
(* takes its own steps through the store and the file it is given.        *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, DeviceKeyMigrationTraceData

VARIABLES file, kc, up, pinned, pc, s, f, k, nextKey, crashes, locks, losses, stuck, refusals, i

M == INSTANCE DeviceKeyMigration WITH MaxCrashes <- Len(Trace), MaxLocks <- Len(Trace), MaxLosses <- Len(Trace),
                                      MaxRefusals <- Len(Trace),
                                      MaxStuck <- Len(Trace), MaxKey <- TraceMaxKey, FailLoud <- TRUE,
                                      VerifyAfterAdd <- TRUE

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "start"    -> M!Start
      [] r.op = "readkc"   -> M!ReadKc
      [] r.op = "readfile" -> M!ReadFile
      [] r.op = "make"     -> M!Make
      [] r.op = "add"      -> M!Add
      [] r.op = "readback" -> M!ReadBack
      [] r.op = "remove"   -> M!Remove
      [] r.op = "done"     -> M!Done
      [] r.op = "fail"     -> M!Fail
      [] r.op = "crash"    -> M!Crash
      [] r.op = "lock"     -> M!Lock
      [] r.op = "unlock"   -> M!Unlock
      [] OTHER             -> FALSE

\* The state is the code's in record r.
Is(r) == file = r.file /\ kc = r.kc /\ up = r.up /\ pinned = r.pinned

IsNext(r) ==
    /\ file' = r.file /\ kc' = r.kc /\ up' = r.up /\ pinned' = r.pinned
    /\ (r.op = "done" => s = r.key)
    \* what the add answered: a refused add ends the pass, one said yes to (kept or lost) goes on
    /\ (r.op = "add" => (pc' # "fail") = r.ok)

TraceMatches == Is(Trace[i])

traceVars == <<file, kc, up, pinned, pc, s, f, k, nextKey, crashes, locks, losses, stuck, refusals, i>>

TraceInit == M!Init /\ Is(Trace[1]) /\ i = 1

\* The spec's step, by the one of its branches that ends in the code's state: a step none of whose branches does is a
\* deadlock.
TraceNext == i < Len(Trace) /\ Step(Trace[i + 1]) /\ IsNext(Trace[i + 1]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
OneKey == M!OneKey
KeyKept == M!KeyKept
NeverMakeOverKey == M!NeverMakeOverKey
=============================================================================
