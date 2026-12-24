------------------------- MODULE CoreInterfaceTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real core/interface    *)
(* Session (core/tests/interface_walk.cpp) is a behaviour of               *)
(* CoreInterface.tla (Mode "interface").                                   *)
(***************************************************************************)
EXTENDS CoreInterface, CoreInterfaceTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "q_hello" -> QueueHello(r.side, r.major, r.minMinor, r.helloMinor, r.size, r.truncated)
      [] r.op = "q_msg"   -> QueueMsg(r.kind, r.size, r.truncated, r.rescue, r.hasHandle)
      [] r.op = "send_in" -> CoreSendInput(r.rescue, r.size)
      [] r.op = "send_paste" -> CoreSendPaste(r.size, r.hasHandle)
      [] r.op = "recv"    -> RecvFrame
      [] r.op = "close"   -> CloseSession
      [] r.op = "new"     -> NewSession
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ phase = r.phase
    /\ peerMajor = r.peerMajor
    /\ peerMinMinor = r.peerMinMinor
    /\ peerSide = r.peerSide
    /\ helloCount = r.helloCount
    /\ rescueDelivered = r.rescueDelivered
    /\ preHelloDelivered = r.preHelloDelivered
    /\ badFrameDelivered = r.badFrameDelivered
    /\ minor = r.minor
    /\ newToOld = r.newToOld
=============================================================================
