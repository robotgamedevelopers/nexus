------------------------ MODULE DescriptorSlotsTrace ------------------------
(* Binds DescriptorSlots to the code: tests/descriptor_slots_walk.cpp drives the real AsyncJobCoordinator and records, *)
(* after every step, which of its jobs have started and which wait. Each record must be one step of the model, and     *)
(* the state the model reaches the one the coordinator reported.                                                        *)
EXTENDS DescriptorSlots, DescriptorSlotsTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "submit" -> Submit(r.ai)
      [] r.op = "finish" -> Finish(r.job)
      [] r.op = "drop"   -> Drop(r.job)
      [] OTHER           -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN \A j \in Jobs : st[j] = r.st[j]
=============================================================================
