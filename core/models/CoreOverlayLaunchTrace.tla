----------------------- MODULE CoreOverlayLaunchTrace -----------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real                   *)
(* OverlaySettingsWait and OverlayHotkeyHolder (core/tests/                *)
(* overlay_launch_walk.cpp) is a behaviour of CoreOverlayLaunch.tla.       *)
(***************************************************************************)
EXTENDS CoreOverlayLaunch, CoreOverlayLaunchTraceData, Integers, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Matches == LET r == Trace[cursor] IN
    asked = r.asked /\ from = r.from /\ wanted = r.wanted /\ held = r.held /\ taken = r.taken /\ did = r.did

Step(r) ==
    CASE r.op = "ask"      -> Ask
      [] r.op = "timeup"   -> TimeUp
      [] r.op = "settings" -> Settings(r.key)
      [] r.op = "fallback" -> FallBack
      [] r.op = "gone"     -> Gone
      [] r.op = "others"   -> Others /\ taken' = r.taken
      [] OTHER             -> FALSE

TraceInit == Init /\ cursor = 1 /\ taken = Trace[1].taken
TraceNext == \/ cursor < Len(Trace) /\ cursor' = cursor + 1 /\ Step(Trace[cursor'])
             \/ cursor = Len(Trace) /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
