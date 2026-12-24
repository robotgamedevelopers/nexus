------------------------- MODULE RescueTime -------------------------
EXTENDS Naturals
CONSTANT Fault
VARIABLES asleep, delay, left, frame, beat, last
vars == <<asleep, delay, left, frame, beat, last>>
Init == /\ asleep = FALSE /\ delay = 0 /\ left = 0
        /\ frame = 0 /\ beat = 0 /\ last = "init"

Ops == {"suspend", "wake", "fail", "recover", "frame", "beat", "tick"}
Decay(t) == IF t > 0 THEN t - 1 ELSE 0
Backoff == IF delay = 0 THEN 1 ELSE IF delay >= 16 THEN 30 ELSE 2 * delay
Step(op) ==
    /\ last' = op
    /\ asleep' = CASE op = "suspend" -> TRUE [] op = "wake" -> FALSE [] OTHER -> asleep
    /\ delay' = CASE op = "fail" -> Backoff [] op = "recover" -> 0 [] OTHER -> delay
    /\ left' = CASE op = "fail" -> IF Fault = "immediate" THEN 0 ELSE Backoff
                 [] op = "recover" -> 0 [] op = "tick" -> Decay(left) [] OTHER -> left
    /\ frame' = CASE op = "frame" \/ (op = "wake" /\ Fault # "stale") -> 5
                  [] op = "tick" -> Decay(frame) [] OTHER -> frame
    /\ beat' = CASE op \in {"beat", "wake"} -> 5 [] op = "tick" -> Decay(beat) [] OTHER -> beat
Next == \E op \in Ops : Step(op)
Spec == Init /\ [][Next]_vars
Rearmed == last = "wake" => frame = 5 /\ beat = 5 /\ ~asleep
Delayed == last = "fail" => left = delay /\ delay \in {1,2,4,8,16,30}
=====================================================================
