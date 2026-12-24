----------------------- MODULE SwapReadTrace -----------------------
EXTENDS Naturals, Sequences, SwapReadTraceData
VARIABLES readers, queued, state, i
S == INSTANCE SwapRead WITH Bug <- "none"
vars == <<readers, queued, state, i>>
Start == S!Init /\ i = 1
Step ==
    /\ i < Len(Trace) /\ i' = i + 1
    /\ CASE Trace[i + 1].op = "ask" -> S!Ask
         [] Trace[i + 1].op = "clear" -> S!Clear
         [] Trace[i + 1].op = "stop" -> S!Shutdown
         [] OTHER -> S!Finish(Trace[i + 1].op)
Spec == Start /\ [][Step]_vars
Matches == /\ state = Trace[i].state
           /\ readers = Trace[i].readers
           /\ S!OneReader /\ S!StopReturns /\ S!CurrentOnly
====================================================================
