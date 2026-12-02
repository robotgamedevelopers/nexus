-------------------------- MODULE DriverChoiceTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the server's own        *)
(* drivers (src/server/drivers.cpp over Supervisor, the Hub and the store, *)
(* two AIs, their drivers fake processes) is a behaviour of               *)
(* DriverChoice.tla.                                                       *)
(*                                                                         *)
(* tests/server/driver_choice_test, given a seed, walks prompts (to a     *)
(* driver in any phase), hellos, turns ending, child agents, exits of     *)
(* ended drivers, crashes and the recoveries after them, starts that fail *)
(* (a program that dies before its hello, a line whose program does not   *)
(* exist), reloads of an AI's settings and of ais.json's retire_at_idle,  *)
(* changes of each AI's line in the drivers file (its ai-uses line, its   *)
(* ai line's harness, a line that does not read), the server's reads of a *)
(* line that did not read, and swaps to a new image (its record carrying  *)
(* each driver's line) whose harnesses may report differently. Each       *)
(* record also holds, for the rule, whether the AI's last read gave no    *)
(* driver (unres), whether its running driver's identity and directory    *)
(* still match its configuration (intact, Supervisor::fieldsKept) and the *)
(* AIs whose open turn the step stopped (cut). It writes                  *)
(* DriverChoiceTraceData.tla beside this module: one record per step,     *)
(* each AI's state after it as tuples in the order of AIOrder, and the    *)
(* program each step started for each AI (spawned: what the fake host     *)
(* ran, never a label the server holds). Each record after the first must *)
(* be one step of DriverChoice's Next from the one before, or no change   *)
(* at all (a deadlock otherwise).                                          *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, DriverChoiceTraceData

CONSTANTS AIs, Lines, Default, Second, SecondHome, SecondAIs, BrokenLines, Primary, Accounted, Bug

\* The order of the AIs in a record's tuples: the walk's ada and bo.
AIOrder == <<"a", "b">>

VARIABLES choice, conf, unres, intact, slot, drv, runH, oldH, phase, procs, kept, waiting, owed, stuck, reports, hold,
    spawned, ended, cut, l

S == INSTANCE DriverChoice

specVars == <<choice, conf, unres, intact, slot, drv, runH, oldH, phase, procs, kept, waiting, owed, stuck, reports, hold,
             spawned, ended, cut>>
traceVars == <<choice, conf, unres, intact, slot, drv, runH, oldH, phase, procs, kept, waiting, owed, stuck, reports, hold,
              spawned, ended, cut, l>>

\* A record's tuple as a function of the AIs.
F(t) == [a \in AIs |-> t[CHOOSE i \in 1 .. Len(AIOrder) : AIOrder[i] = a]]

Is(k) ==
    LET r == Trace[k] IN
    /\ choice = F(r.choice) /\ conf = F(r.conf) /\ unres = F(r.unres) /\ intact = F(r.intact) /\ slot = F(r.slot)
    /\ drv = F(r.drv) /\ runH = F(r.runH) /\ oldH = F(r.oldH) /\ cut = r.cut
    /\ phase = F(r.phase) /\ procs = F(r.procs) /\ kept = F(r.kept) /\ waiting = F(r.waiting) /\ owed = F(r.owed)
    /\ stuck = F(r.stuck) /\ reports = r.reports /\ hold = F(r.hold) /\ spawned = F(r.spawned) /\ ended = r.ended

Becomes(k) ==
    LET r == Trace[k] IN
    /\ choice' = F(r.choice) /\ conf' = F(r.conf) /\ unres' = F(r.unres) /\ intact' = F(r.intact) /\ slot' = F(r.slot)
    /\ drv' = F(r.drv) /\ runH' = F(r.runH) /\ oldH' = F(r.oldH) /\ cut' = r.cut
    /\ phase' = F(r.phase) /\ procs' = F(r.procs) /\ kept' = F(r.kept) /\ waiting' = F(r.waiting)
    /\ owed' = F(r.owed) /\ stuck' = F(r.stuck) /\ reports' = r.reports /\ hold' = F(r.hold)
    /\ spawned' = F(r.spawned) /\ ended' = r.ended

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
FlipCutsNothing == S!FlipCutsNothing
RetireCutsNoWork == S!RetireCutsNoWork
OtherUntouched == S!OtherUntouched
StartsOnRead == S!StartsOnRead
PromptsGoToChosen == S!PromptsGoToChosen
FieldsKept == S!FieldsKept
ProblemEndsNothing == S!ProblemEndsNothing

=============================================================================
