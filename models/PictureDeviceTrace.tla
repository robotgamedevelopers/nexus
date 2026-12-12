-------------------------- MODULE PictureDeviceTrace -------------------------
EXTENDS Naturals, Sequences, PictureDeviceTraceData
VARIABLES device, source, resident, overlap, i, count
P == INSTANCE PictureDevice WITH WorkerAsk <- FALSE
vars == <<device, source, resident, overlap, i, count>>
Step(r) == CASE r.op = "begin" -> P!BeginMove
             [] r.op = "detach" -> P!Detach
             [] r.op = "restore" -> P!Restore
             [] r.op = "open" -> P!Open
             [] r.op = "draw" -> P!Draw
Init == P!Init /\ i = 0 /\ count = 0
Advance == /\ i < Len(Trace)
           /\ i' = i + 1
           /\ Step(Trace[i'])
           /\ count' = IF ~resident /\ resident' THEN count + 1 ELSE count
Next == Advance \/ (i = Len(Trace) /\ UNCHANGED vars)
TraceSpec == Init /\ [][Next]_vars
TraceMatches == i = 0 \/ (Trace[i].opened = source /\ Trace[i].loads = count)
=============================================================================
