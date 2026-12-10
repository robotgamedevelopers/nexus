----------------------------- MODULE AppWallTrace -----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real C++ engine wall   *)
(* policy + preflight + secret guard + kernel planner (app/wall/) is a     *)
(* behaviour of AppWall.tla (Mode "wall").                                 *)
(***************************************************************************)
EXTENDS AppWall, AppWallTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "select_seat" -> SelectSeat(r.seat)
      [] r.op = "plan_wall"   -> PlanWall(r.reqR, r.reqW, r.wantNetDeny, r.allow22, r.unwalled)
      [] r.op = "preflight"   -> Preflight(r.walksRoot, r.hasSecret)
      [] r.op = "request_provider" -> RequestProvider
      [] r.op = "spawn"       -> Spawn
      [] r.op = "child_read"  -> ChildAttemptRead(r.path)
      [] r.op = "child_write" -> ChildAttemptWrite(r.path)
      [] r.op = "finish"      -> FinishChild
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ seat = r.seat
    /\ phase = r.phase
    /\ adminUnwalled = r.adminUnwalled
    /\ readGrants = r.readGrants
    /\ writeGrants = r.writeGrants
    /\ netDeny = r.netDeny
    /\ allowPort22 = r.allowPort22
    /\ sshEnvPresent = r.sshEnvPresent
    /\ sshClientBlocked = r.sshClientBlocked
    /\ allowedSockets = r.allowedSockets
    /\ commandWalksRoot = r.commandWalksRoot
    /\ envOrArgvHasSecret = r.envOrArgvHasSecret
    /\ childReadReached = r.childReadReached
    /\ childWriteReached = r.childWriteReached
    /\ wantsProvider = r.wantsProvider
=============================================================================
