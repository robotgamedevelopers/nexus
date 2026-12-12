--------------------------- MODULE GameSprintTrace ---------------------------
EXTENDS GameSprint, GameSprintTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "restart_bus" -> RestartBus
      [] r.op = "rehook"      -> RehookSeat(r.seat)
      [] r.op = "hold_seat"   -> ToggleHoldSeat(r.seat, r.hold)
      [] r.op = "deal_work"   -> DealWork(r.card, r.seat)
      [] r.op = "finish_work" -> FinishWork(r.card, r.seat, r.touched)
      [] r.op = "deal_read"   -> DealRead(r.card, r.seat)
      [] r.op = "submit_read" -> SubmitRead(r.card, r.seat, r.yes)
      [] r.op = "run_gates"   -> RunGates(r.card, r.ok)
      [] r.op = "retest_base" -> RetestBaseMoved(r.card)
      [] r.op = "land_card"   -> LandCard(r.card)
      [] r.op = "retry_lr"    -> RetryLandRate
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ busGen = r.busGen
    /\ seatRole = r.seatRole
    /\ seatHeld = r.seatHeld
    /\ seatSession = r.seatSession
    /\ seatHand = r.seatHand
    /\ cardState = r.cardState
    /\ cardAuthors = r.cardAuthors
    /\ workHolders = r.workHolders
    /\ cardReviewers = r.cardReviewers
    /\ cardReadOk = r.cardReadOk
    /\ cardGateOk = r.cardGateOk
    /\ cardPaths = r.cardPaths
    /\ landRateOpen = r.landRateOpen
    /\ retriedAfterDone = r.retriedAfterDone
=============================================================================
