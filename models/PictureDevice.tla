---------------------------- MODULE PictureDevice ----------------------------
EXTENDS Naturals
CONSTANT WorkerAsk
VARIABLES device, source, resident, overlap
vars == <<device, source, resident, overlap>>

\* One picture opened once. Move is Studio entering SetDevice up to the point
\* where it has drained the cache's own work. A pending source open may finish
\* anywhere. Only the frame asks the cache, on the same thread as the move.
Init == /\ device = "live" /\ source = FALSE /\ resident = FALSE /\ overlap = FALSE

Open == /\ ~source /\ source' = TRUE
        /\ UNCHANGED device
        /\ resident' = (WorkerAsk /\ device = "live")
        /\ overlap' = (WorkerAsk /\ device = "moving")

BeginMove == /\ device = "live" /\ device' = "moving"
             /\ UNCHANGED <<source, resident, overlap>>
Detach == /\ device = "moving" /\ device' = "lost"
          /\ resident' = FALSE /\ UNCHANGED <<source, overlap>>
Restore == /\ device = "lost" /\ device' = "live"
           /\ UNCHANGED <<source, resident, overlap>>

\* Frame ask through to realization. Prax may drain it within the move,
\* before invalidating all the old device's regions.
Draw == /\ source /\ device = "live" /\ resident' = TRUE
        /\ UNCHANGED <<device, source, overlap>>
Next == Open \/ BeginMove \/ Detach \/ Restore \/ Draw
Spec == Init /\ [][Next]_vars
ExclusiveMove == ~overlap
NoStaleRegion == resident => source /\ device # "lost"
=============================================================================
