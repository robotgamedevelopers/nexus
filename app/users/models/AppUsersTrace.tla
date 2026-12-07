--------------------------- MODULE AppUsersTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of app/users/ C++ policy,     *)
(* ensure_user, and launch_as drop sequence is a behaviour of AppUsers.    *)
(***************************************************************************)
EXTENDS AppUsers, AppUsersTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "select_seat"  -> SelectSeat(r.seat)
      [] r.op = "ensure_user"  -> EnsureUser(r.reqUid, r.reqGroups, r.reqMode, r.symlinkHome)
      [] r.op = "begin_launch" -> BeginLaunch(r.asOwner, r.wallOk)
      [] r.op = "drop_sup"     -> DropSupGroups
      [] r.op = "drop_gid"     -> DropGid
      [] r.op = "drop_uid"     -> DropUid
      [] r.op = "verify_drop"  -> VerifyIrreversibleAndWall
      [] r.op = "probe_read"   -> ProbeReadHome(r.targetSeat)
      [] r.op = "finish"       -> Finish
      [] OTHER                 -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ seat = r.seat
    /\ phase = r.phase
    /\ uidMap = r.uidMap
    /\ homeMode = r.homeMode
    /\ procUid = r.procUid
    /\ procEuid = r.procEuid
    /\ procSuid = r.procSuid
    /\ procGid = r.procGid
    /\ procSupGroups = r.procSupGroups
    /\ adminAudited = r.adminAudited
    /\ wallReady = r.wallReady
    /\ siblingReads = r.siblingReads
=============================================================================
