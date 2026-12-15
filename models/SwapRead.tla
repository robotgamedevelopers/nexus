-------------------------- MODULE SwapRead --------------------------
\* SwapCheck owns one reader slot. A later request supersedes the old
\* result immediately, even if its bytes are still being read. The server
\* loop calls look after an observed completion. The queued request then
\* starts, unless clear or shutdown has cancelled it.
EXTENDS Naturals
CONSTANT Bug
VARIABLES readers, queued, state
vars == <<readers, queued, state>>
Init == readers = 0 /\ queued = FALSE /\ state = "none"

Ask ==
    /\ readers' = IF Bug = "unbounded" THEN readers + 1 ELSE 1
    /\ queued' = (readers > 0)
    /\ state' = "running"
Clear ==
    /\ UNCHANGED readers
    /\ queued' = FALSE /\ state' = "none"
Finish(result) ==
    /\ readers > 0
    /\ readers' = IF queued THEN 1 ELSE 0
    /\ queued' = FALSE
    /\ state' = IF state = "none" \/ queued THEN state ELSE result
Shutdown ==
    /\ state' = IF readers > 0 /\ Bug = "join" THEN "blocked" ELSE "stopped"
    /\ queued' = FALSE /\ UNCHANGED readers
Next == state \notin {"stopped", "blocked"} /\
        (Ask \/ Clear \/ Finish("whole") \/ Finish("damaged") \/ Shutdown)
Spec == Init /\ [][Next]_vars
OneReader == readers <= 1
StopReturns == state # "blocked"
CurrentOnly == queued => state = "running" /\ readers = 1
=====================================================================
