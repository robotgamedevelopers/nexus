-------------------------- MODULE DriverChoiceTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the server's own        *)
(* drivers (src/server/drivers.cpp over Supervisor, the Hub and the store, *)
(* two AIs on one harness, their drivers fake processes) is a behaviour   *)
(* of DriverChoice.tla.                                                    *)
(*                                                                         *)
(* tests/server/driver_choice_test, given a seed, walks prompts, hellos,  *)
(* turns ending, child agents, exits of ended drivers, flips of each AI's *)
(* ai-driver line and swaps, and writes DriverChoiceTraceData.tla beside  *)
(* this module: one record per step, each AI's state after it, as tuples  *)
(* in the order of AIOrder. Each record after the first must be one step  *)
(* of DriverChoice's Next from the one before, or no change at all (a     *)
(* deadlock otherwise).                                                    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, DriverChoiceTraceData

CONSTANTS AIs, Lines, Default, Bug

\* The order of the AIs in a record's tuples: the walk's ada and bo.
AIOrder == <<"a", "b">>

VARIABLES choice, conf, drv, phase, procs, kept, waiting, reports, hold, ended, l

S == INSTANCE DriverChoice

specVars == <<choice, conf, drv, phase, procs, kept, waiting, reports, hold, ended>>
traceVars == <<choice, conf, drv, phase, procs, kept, waiting, reports, hold, ended, l>>

\* A record's tuple as a function of the AIs.
F(t) == [a \in AIs |-> t[CHOOSE i \in 1 .. Len(AIOrder) : AIOrder[i] = a]]

Is(k) ==
    LET r == Trace[k] IN
    /\ choice = F(r.choice) /\ conf = F(r.conf) /\ drv = F(r.drv) /\ phase = F(r.phase) /\ procs = F(r.procs)
    /\ kept = F(r.kept) /\ waiting = F(r.waiting) /\ reports = F(r.reports) /\ hold = F(r.hold) /\ ended = r.ended

Becomes(k) ==
    LET r == Trace[k] IN
    /\ choice' = F(r.choice) /\ conf' = F(r.conf) /\ drv' = F(r.drv) /\ phase' = F(r.phase)
    /\ procs' = F(r.procs) /\ kept' = F(r.kept) /\ waiting' = F(r.waiting) /\ reports' = F(r.reports)
    /\ hold' = F(r.hold) /\ ended' = r.ended

TraceMatches == Is(l)

TraceInit == l = 1 /\ S!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ S!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
OneDriver == S!OneDriver
NoIdleOnOldChoice == S!NoIdleOnOldChoice
FlipCutsNothing == S!FlipCutsNothing
RetireCutsNoWork == S!RetireCutsNoWork
OtherUntouched == S!OtherUntouched
StartsOnRead == S!StartsOnRead

=============================================================================
