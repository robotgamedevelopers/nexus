----------------------- MODULE WindowPresenterTrace -----------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real core/window       *)
(* Presenter (core/tests/window_walk.cpp) is a behaviour of                *)
(* WindowPresenter.tla (Mode "window").                                    *)
(***************************************************************************)
EXTENDS WindowPresenter, WindowPresenterTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "init"         -> ActivateInitial(r.owner)
      [] r.op = "submit"       -> SubmitSurface(r.owner, r.size)
      [] r.op = "req_swap"     -> RequestSwap(r.owner)
      [] r.op = "commit"       -> CommitFrame
      [] r.op = "rollback"     -> Rollback(r.owner)
      [] r.op = "crash"        -> OwnerCrash(r.owner)
      [] r.op = "resize"       -> Resize(r.size)
      [] r.op = "rescue_enter" -> RescueChordEnter
      [] r.op = "rescue_exit"  -> RescueChordToggleExit(r.owner)
      [] r.op = "exit_rescue"  -> ExitRescue(r.owner)
      [] r.op = "input"        -> NormalInput
      [] OTHER                 -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ activeOwner = r.active
    /\ presentedSurface = r.presented
    /\ swapPending = r.swapPending
    /\ rescueMode = r.rescue
    /\ stretched = r.stretched
    /\ blankOnSwap = r.blank
    /\ rescueLeaked = r.leaked
    /\ crashDropped = r.dropped
=============================================================================
