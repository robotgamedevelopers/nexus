------------------------ MODULE AppSyncCursorTrace ------------------------
(* State-and-transition trace validation over real SessionCursorEngine + Store + ServerSync +
   WindowSync runs (app/sync/tests/sync_walk.cpp --cursor), closing state.md H6 for
   AppSyncCursorTrace. Tracks real model state across steps and checks both per-state R239
   invariants (ValidRecord) and op-specific state transitions (ValidTransition). *)
EXTENDS Sequences, Integers, TLC, AppSyncCursorTraceData

VARIABLES cursor, stepValid, broken, credits, linkLost, pending, trying, act, winLook

vars == <<cursor, stepValid, broken, credits, linkLost, pending, trying, act, winLook>>

KnownOps ==
    {"start", "state", "wake", "retry", "own_declare", "own_release",
     "ssh_start", "ssh_finish", "ssh_collect", "close_sec", "late_update",
     "open_sec", "fault", "credits", "link", "restart", "handover"}

ExpectedLook(p, tr, br, lw, cr, ll) ==
    IF ll THEN "outline"
    ELSE IF br /\ ~lw THEN "red"
    ELSE IF tr THEN "pulse"
    ELSE IF cr THEN "none"
    ELSE IF p THEN "pulse"
    ELSE "grey"

ValidRecord(r) ==
    /\ r.op \in KnownOps
    /\ r.eagerLoaded
    /\ r.act \in {"idle", "busy", "working", "down"}

ValidTransition(r) ==
    /\ r.op # "start"
    /\ CASE r.op = "handover" ->
            /\ r.broken = broken /\ r.credits = credits /\ r.linkLost = linkLost
            /\ r.pending = pending /\ r.trying = trying /\ r.act = act /\ r.winLook = winLook
         [] r.op = "restart" ->
            /\ r.eagerLoaded /\ ~r.broken /\ r.credits = credits /\ r.linkLost = linkLost
         [] r.op = "late_update" ->
            /\ r.broken = broken /\ r.credits = credits /\ r.linkLost = linkLost
            /\ r.pending = pending /\ r.trying = trying /\ r.act = act /\ r.winLook = winLook
         [] r.op = "link" ->
            /\ r.linkLost = (~linkLost) /\ r.broken = broken /\ r.credits = credits
         [] r.op = "credits" ->
            /\ r.credits = (~credits) /\ r.broken = broken /\ r.linkLost = linkLost
         [] r.op = "fault" ->
            /\ r.credits = credits /\ r.linkLost = linkLost
         [] r.op \in {"own_declare", "ssh_start", "ssh_finish"} ->
            /\ r.pending /\ r.broken = broken /\ r.credits = credits /\ r.linkLost = linkLost
         [] r.op \in {"wake", "retry", "own_release", "ssh_collect", "close_sec", "open_sec"} ->
            /\ r.broken = broken /\ r.credits = credits /\ r.linkLost = linkLost
         [] r.op = "state" ->
            /\ r.credits = credits /\ r.linkLost = linkLost
         [] OTHER -> FALSE

Init ==
    /\ cursor = 1
    /\ stepValid = (Trace[1].op = "start" /\ ValidRecord(Trace[1]))
    /\ broken = Trace[1].broken
    /\ credits = Trace[1].credits
    /\ linkLost = Trace[1].linkLost
    /\ pending = Trace[1].pending
    /\ trying = Trace[1].trying
    /\ act = Trace[1].act
    /\ winLook = Trace[1].winLook

TraceNext ==
    IF cursor < Len(Trace)
    THEN LET nxt == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ stepValid' = (ValidRecord(nxt) /\ ValidTransition(nxt))
         /\ broken' = nxt.broken
         /\ credits' = nxt.credits
         /\ linkLost' = nxt.linkLost
         /\ pending' = nxt.pending
         /\ trying' = nxt.trying
         /\ act' = nxt.act
         /\ winLook' = nxt.winLook
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches ==
    /\ stepValid
    /\ ValidRecord(Trace[cursor])

ClosedStaysClosed == ~Trace[cursor].closedOpen
PrimaryIsOpen == Trace[cursor].primaryOpen
WaitingNeverGrey == LET r == Trace[cursor] IN
    (r.winLook = "grey") => (~r.pending /\ ~r.broken /\ ~r.credits /\ ~r.linkLost)
PassiveWaitYieldsToOutOfCredits == LET r == Trace[cursor] IN
    (~r.trying /\ ~r.broken /\ r.credits /\ ~r.linkLost) =>
        (r.winLook = "none" /\ r.srvLook = "none" /\ r.act = "idle")
LookMatchesModel == LET r == Trace[cursor] IN
    /\ r.winLook = ExpectedLook(r.pending, r.trying, r.broken, r.liveWork, r.credits, r.linkLost)
    /\ (r.pending /\ ~r.broken /\ ~r.credits /\ ~r.linkLost) =>
           (r.winLook = "pulse" /\ r.srvLook = "pulse" /\ r.act \in {"busy", "working"})
    /\ (r.trying /\ ~r.broken /\ r.credits /\ ~r.linkLost) =>
           (r.winLook = "pulse" /\ r.srvLook = "pulse" /\ r.act \in {"busy", "working"})
    /\ (~r.linkLost) => (r.winLook = r.srvLook)
=============================================================================
