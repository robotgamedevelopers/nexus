------------------------- MODULE RescueTime -------------------------
\* The desktop's timers (app/engine/rescue_time.h), in seconds awake. A sleep
\* of the machine is no step here: AwakeClock does not move in it.
EXTENDS Naturals
CONSTANTS Fault, Settled  \* the code settles after 30; the walk is replayed with that
VARIABLES recovering, lived, up, delay, left, frame, beat, window, age, last
vars == <<recovering, lived, up, delay, left, frame, beat, window, age, last>>
\* up counts the seconds since the first surface; age those since a frame was asked for.
Init == /\ recovering = FALSE /\ lived = FALSE /\ up = 0 /\ delay = 0 /\ left = 0
        /\ frame = 0 /\ beat = 0 /\ window = 0 /\ age = 5 /\ last = "init"

Ops == {"fail", "surface", "frame", "beat", "window", "tick"}
Decay(t) == IF t > 0 THEN t - 1 ELSE 0
Grow(t, most) == IF t < most THEN t + 1 ELSE most
Base == IF Fault # "forever" /\ lived /\ up = Settled THEN 0
        ELSE IF Fault = "eager" /\ lived THEN 0 ELSE delay
Backoff == IF Base = 0 THEN 1 ELSE IF Base >= 16 THEN 30 ELSE 2 * Base
Step(op) ==
    /\ last' = IF op = "fail" THEN op ELSE "other"
    /\ recovering' = CASE op = "fail" -> TRUE [] op = "surface" -> FALSE [] OTHER -> recovering
    /\ lived' = CASE op = "fail" -> FALSE [] op = "surface" -> TRUE [] OTHER -> lived
    /\ up' = CASE op = "fail" -> 0 [] op = "tick" /\ lived -> Grow(up, Settled) [] OTHER -> up
    /\ delay' = IF op = "fail" THEN Backoff ELSE delay
    /\ left' = CASE op = "fail" -> IF Fault = "immediate" THEN 0 ELSE Backoff
                 [] op = "tick" -> Decay(left) [] OTHER -> left
    /\ frame' = CASE op = "frame" \/ (op = "window" /\ Fault = "shared") -> 5
                  [] op = "tick" -> Decay(frame) [] OTHER -> frame
    /\ age' = CASE op = "frame" -> 0 [] op = "tick" -> Grow(age, 5) [] OTHER -> age
    /\ beat' = CASE op = "beat" -> 5 [] op = "tick" -> Decay(beat) [] OTHER -> beat
    /\ window' = CASE op = "window" -> 5 [] op = "tick" -> Decay(window) [] OTHER -> window
Next == \E op \in Ops : Step(op)
Spec == Init /\ [][Next]_vars

Delayed == last = "fail" => left = delay /\ delay \in {1,2,4,8,16,30}
\* A frame's budget is its own: no other answer adds to it.
Own == frame = 5 - age
\* A pair that dies soon after its first surface does not start the delays again; one that settled does.
Patient == [][last' = "fail" /\ lived =>
                 delay' = (IF up = Settled \/ delay = 0 THEN 1 ELSE IF delay >= 16 THEN 30 ELSE 2 * delay)]_vars
=====================================================================
