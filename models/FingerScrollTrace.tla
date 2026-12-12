------------------------ MODULE FingerScrollTrace ------------------------
EXTENDS Integers, Sequences, FingerScrollTraceData
VARIABLES phase, zone, anchor, caught, tap, slots, history, cursor
S == INSTANCE FingerScroll WITH Cap <- Capacity, WrongSlot <- FALSE, LostCatch <- FALSE, NoClamp <- FALSE
all == <<phase, zone, anchor, caught, tap, slots, history, cursor>>

Step(r) ==
    CASE r.op = "down" -> S!Down
      [] r.op = "move" -> S!Move(r.tick,r.pixel)
      [] r.op = "up" -> S!Lift(r.tick,FALSE)
      [] r.op = "cancel" -> S!Lift(r.tick,TRUE)
      [] r.op = "hit" -> S!Hit
      [] r.op = "shrink" -> S!Shrink
      [] r.op = "grow" -> S!Grow
      [] r.op = "settle" -> S!Settle
      [] r.op = "reset" -> S!Reset
      [] OTHER -> FALSE
TraceMatches ==
    cursor > 0 => LET r == Trace[cursor] IN
        /\ phase = r.phase /\ zone = r.zone /\ tap = r.tap /\ caught = r.caught
        /\ S!Count = r.n /\ S!Velocity(r.tick) = r.velocity
        /\ \A j \in 0..(S!Used-1) :
              slots[j] = S!Point(r.times[j+1], r.ys[j+1])
Init == S!Init /\ cursor = 0
Next == IF cursor < Len(Trace) THEN Step(Trace[cursor+1]) /\ cursor' = cursor+1
        ELSE UNCHANGED all
Spec == Init /\ [][Next]_all
Layout == S!Layout
InRange == S!InRange
NoCaughtTap == S!NoCaughtTap
========================================================================
