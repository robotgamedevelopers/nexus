-------------------------- MODULE HookHandoverTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of app/engine/outside_bus_port.h, *)
(* driven for real by app/tests/outside_handover_walk.cpp, is a behaviour  *)
(* of HookHandover.tla. The walk runs the real HookPort over real files,   *)
(* does the helper's steps itself (its directory, its pipe, its rename, its *)
(* read), and makes a keep fail by taking the directory away. After each   *)
(* step it writes what is in the pipe, on the disk and in the events. Each *)
(* record after the first must be one step of HookHandover's Next from the *)
(* one before; a step the spec cannot take is a deadlock.                  *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, HookHandoverTraceData

VARIABLES msg, helper, placed, got, full, want, state, said, taken, filed, disk, dropped, l

R == INSTANCE HookHandover WITH MaxMsg <- TraceMax, Mode <- "ok"

traceVars == <<msg, helper, placed, got, full, want, state, said, taken, filed, disk, dropped, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ msg = s.msg /\ helper = s.helper /\ placed = s.placed /\ got = s.got /\ full = s.full
    /\ want = s.want /\ state = s.state /\ said = s.said /\ taken = s.taken /\ filed = s.filed
    /\ disk = s.disk /\ dropped = s.dropped

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ msg' = s.msg /\ helper' = s.helper /\ placed' = s.placed /\ got' = s.got /\ full' = s.full
    /\ want' = s.want /\ state' = s.state /\ said' = s.said /\ taken' = s.taken /\ filed' = s.filed
    /\ disk' = s.disk /\ dropped' = s.dropped

TraceInit == l = 1 /\ R!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ R!Next
    /\ Becomes(l + 1)

\* The end of the trace: stutter, so that a trace read to its end is no deadlock.
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

NothingHalfGiven == R!NothingHalfGiven
YesOnlyWhenTaken == R!YesOnlyWhenTaken
KeptIsOnDisk == R!KeptIsOnDisk
=============================================================================
