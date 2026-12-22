------------------------- MODULE WindowScratchTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real SharedScratch is   *)
(* a behaviour of WindowScratch.tla (Mode "shared").                       *)
(* core/tests/window_scratch_walk.cpp drives one SharedScratch (bound 2     *)
(* bytes) from three slots in a seeded walk: a slot holding a lease         *)
(* releases it, any other asks for 1 to 3 bytes. It writes                  *)
(* WindowScratchTraceData.tla: Trace[1] the start, then one record per      *)
(* action with what the code said after it: holder(), each slot's          *)
(* Lease::held() and capacity(). The spec picks the branch the model would  *)
(* take; Matches requires the model's state to be the code's.              *)
(* What the trace does not reach: two threads at once (core/tests/          *)
(* window_scratch_test.cpp races two slots and must see both orders) and a *)
(* failed allocation (a stutter in the model).                             *)
(***************************************************************************)
EXTENDS WindowScratch, WindowScratchTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "acquire" ->
            IF r.n > Limit THEN TooLong(r.s, r.n)
            ELSE IF holder = 0 THEN Acquire(r.s, r.n) ELSE Busy(r.s, r.n)
      [] r.op = "release" -> Release(r.s)
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    /\ holder = Trace[cursor].held
    /\ [s \in Slots |-> pc[s] = "using"] = Trace[cursor].leased
    /\ cap[Shared] = Trace[cursor].cap
=============================================================================
