--------------------------- MODULE AnswerRoomTrace ---------------------------
(* Binds AnswerRoom to the code: tests/answer_room_walk.cpp drives the real RoomQueue and records, after every step,   *)
(* which of its calls are in and which wait. Each record must be one step of the model, and the state the model        *)
(* reaches the one the queue reported.                                                                                  *)
EXTENDS AnswerRoom, AnswerRoomTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "ask"   -> Ask(r.ai, r.size)
      [] r.op = "leave" -> Leave(r.call)
      [] OTHER          -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ \A c \in Calls : st[c] = r.st[c]
    /\ SumOf(In(st), size) = r.held
=============================================================================
