------------------------ MODULE AppSyncCursorTrace ------------------------
(* Trace validation over real SessionCursorEngine + Store + ServerSync + WindowSync runs
   (app/sync/tests/sync_walk.cpp --cursor). Verifies every step maintains R239 (waiting never
   grey, grey iff stopped and waiting on nothing, eager durable load on restart, handover, link). The walk refuses
   commits at seeded steps (the store's payload cap, and a failed write followed by a fail stop) and records whether
   memory still matches the store (row 3.8). *)
EXTENDS Sequences, Integers, TLC, AppSyncCursorTraceData

VARIABLES cursor, stepValid

vars == <<cursor, stepValid>>

ExpectedLook(pending, trying, broken, liveWork, credits, linkLost) ==
    IF linkLost THEN "outline"
    ELSE IF broken /\ ~liveWork THEN "red"
    ELSE IF trying THEN "pulse"
    ELSE IF credits THEN "none"
    ELSE IF pending THEN "pulse"
    ELSE "grey"

ValidRecord(r) ==
    /\ r.eagerLoaded
    /\ ~r.closedOpen      \* ClosedStaysClosed: a closed session is not open again until register_session
    /\ r.primaryOpen     \* PrimaryIsOpen: the primary is an open session
    /\ r.memDisk         \* MemoryMatchesDisk (row 3.8): a fresh engine on the store reads back what memory serves,
                         \* after every refused edit (refused_*) and after a fail stop (failstop)
    /\ r.act \in {"idle", "busy", "working", "down"}
    /\ r.winLook = ExpectedLook(r.pending, r.trying, r.broken, r.liveWork, r.credits, r.linkLost)
    /\ (r.winLook = "grey") => (~r.pending /\ ~r.broken /\ ~r.credits /\ ~r.linkLost)
    /\ (r.pending /\ ~r.broken /\ ~r.credits /\ ~r.linkLost) =>
           (r.winLook = "pulse" /\ r.srvLook = "pulse" /\ r.act \in {"busy", "working"})
    /\ (r.trying /\ ~r.broken /\ r.credits /\ ~r.linkLost) =>
           (r.winLook = "pulse" /\ r.srvLook = "pulse" /\ r.act \in {"busy", "working"})
    /\ (~r.trying /\ ~r.broken /\ r.credits /\ ~r.linkLost) =>
           (r.winLook = "none" /\ r.srvLook = "none" /\ r.act = "idle")
    /\ (~r.linkLost) => (r.winLook = r.srvLook)

Init ==
    /\ cursor = 1
    /\ stepValid = (Trace[1].op = "start" /\ ValidRecord(Trace[1]))

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ stepValid' = ValidRecord(Trace[cursor'])
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches ==
    /\ stepValid
    /\ ValidRecord(Trace[cursor])
=============================================================================
