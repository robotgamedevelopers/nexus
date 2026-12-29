---------------------------- MODULE CoreStopTrace ----------------------------
\* Walks over the real OrderedStop (core/tests/ordered_stop_walk.cpp), one stop after another, step by step.
EXTENDS CoreStop, CoreStopTraceData, Sequences
VARIABLE cursor
allVars == <<cursor, vars>>
Do(r) == CASE r.op = "tick" -> Tick [] r.op = "drivers" -> DriversEnd [] r.op = "whole" -> Finishes
           [] r.op = "program" -> ProgramEnds(r.step)
           [] r.op = "engine" -> EngineEnds_ [] r.op = "window" -> WindowEnds
           [] r.op = "kill_server" -> KillServer [] r.op = "kill_window" -> KillWindow
           [] r.op = "core" -> CoreEnds [] r.op = "next" -> StartNext
           [] r.op = "again" -> /\ next /\ t' = 0 /\ core' = "waits" /\ server' = "ending" /\ window' = r.window
                                /\ drivers' = "run" /\ step' = r.step /\ hung' = r.hung /\ next' = FALSE
                                /\ how' = r.how /\ told' = Tells(r.step) /\ quiet' = r.quiet
           [] OTHER -> FALSE
TraceInit == Init /\ cursor = 1 /\ step = Trace[1].step /\ hung = Trace[1].hung /\ how = Trace[1].how /\ quiet = Trace[1].quiet
TraceNext == \/ cursor < Len(Trace) /\ cursor' = cursor + 1 /\ Do(Trace[cursor'])
                /\ (Trace[cursor'].op # "again" => UNCHANGED kept)
             \/ cursor = Len(Trace) /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
Matches == LET r == Trace[cursor] IN t = r.t /\ core = r.core /\ server = r.server /\ window = r.window /\ drivers = r.drivers /\ step = r.step
              /\ hung = r.hung /\ next = r.next /\ how = r.how /\ told = r.told /\ quiet = r.quiet
=============================================================================
