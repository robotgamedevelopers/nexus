-------------------------- MODULE FingerScroll --------------------------
\* src/finger_scroll.cpp. A contact starts at y=0 at tick 0. One tick is
\* 1/80 s, so the 100 ms window admits ages 0..8. Positions are whole pixels.
\* The sample ring is physical, indexed from zero. history is an independent
\* append-only oracle for the gesture. Ignore inactive slots after a press.
\* The curves themselves are continuous. Keep the side of either band and
\* distinguish a frame just after hitting the bottom from a settled frame.
EXTENDS Integers, Sequences

CONSTANTS Cap, WrongSlot, LostCatch, NoClamp
ASSUME Cap >= 3

VARIABLES phase, zone, anchor, caught, tap, slots, history
vars == <<phase, zone, anchor, caught, tap, slots, history>>

Point(t,y) == [tick |-> t, pixel |-> y]
Empty == [j \in 0..(Cap-1) |-> Point(0,0)]
Count == Len(history)
Kept == IF Count < Cap THEN Count ELSE Cap
\* With no clamp the search can visit the newest slot a second time.
\* Keep the independent history oracle bounded even in that witness.
Used == IF NoClamp THEN Count ELSE Kept
Last == (Count - 1) % Cap
Back(k) == (Count - 1 - k) % Cap
Young == {k \in 0..(Used-1) : slots[Last].tick - slots[Back(k)].tick <= 8}
Oldest == Back(CHOOSE k \in Young : \A j \in Young : j <= k)

\* Speed in 840ths of a pixel per tick. Each possible interval 1..8
\* divides 840, so the integer quotient is exact, even on reversal.
Speed(a,b,t) ==
    IF b.tick <= a.tick \/ t - b.tick > 8 THEN 0
    ELSE (b.pixel - a.pixel) * (840 \div (b.tick - a.tick))
Velocity(t) == IF Used < 2 THEN 0 ELSE Speed(slots[Oldest],slots[Last],t)
Oracle(t) ==
    LET live == {i \in (Count-Kept+1)..Count : history[Count].tick - history[i].tick <= 8}
        first == CHOOSE i \in live : \A j \in live : i <= j
    IN Speed(history[first],history[Count],t)

Layout ==
    /\ \A i \in (Count-Kept+1)..Count : slots[(i-1) % Cap] = history[i]
    /\ Count > 0 => Velocity(history[Count].tick) = Oracle(history[Count].tick)
InRange == phase \in {"rest","fling"} => zone = 0
NoCaughtTap == caught => ~tap
Moving == phase \in {"spring","fling"}
Pressed == phase \in {"track","drag"}

Init ==
    /\ phase = "rest" /\ zone = 0 /\ anchor = 0 /\ caught = FALSE /\ tap = FALSE
    /\ slots = Empty /\ history = <<>>

\* Between gestures use a fresh list at rest with range [0,64].
\* Catching motion is a separate Down.
Reset ==
    /\ phase = "rest"
    /\ phase' = "rest" /\ zone' = 0 /\ anchor' = 0 /\ caught' = FALSE /\ tap' = FALSE
    /\ slots' = Empty /\ history' = <<>>
Down ==
    /\ Moving \/ Count = 0
    /\ phase' = "track" /\ caught' = Moving /\ tap' = FALSE
    /\ anchor' = 0 /\ UNCHANGED zone
    /\ slots' = Empty /\ history' = <<Point(0,0)>>

Side(offset) == IF offset < 0 THEN -1 ELSE IF offset > 64 THEN 1 ELSE 0
Move(t,y) ==
    /\ Pressed /\ ~caught /\ t >= history[Count].tick
    /\ LET j == IF WrongSlot /\ Count >= Cap THEN (Count+1) % Cap ELSE Count % Cap
       IN slots' = [slots EXCEPT ![j] = Point(t,y)]
    /\ history' = Append(history,Point(t,y))
    /\ phase' = IF phase = "drag" \/ y <= -10 \/ y >= 10 THEN "drag" ELSE "track"
    /\ anchor' = IF phase = "track" /\ phase' = "drag" THEN y ELSE anchor
    /\ zone' = IF phase = "track" THEN 0 ELSE Side(anchor - y)
    /\ UNCHANGED caught /\ tap' = FALSE

Lift(t,cancel) ==
    /\ Pressed /\ t >= history[Count].tick
    /\ tap' = (~cancel /\ phase = "track" /\ (~caught \/ LostCatch))
    /\ LET v == Velocity(t)
       IN phase' = IF zone # 0 THEN "spring"
                   ELSE IF ~cancel /\ phase = "drag" /\ (v * 80 >= 50 * 840 \/ v * 80 <= -50 * 840)
                        THEN "fling" ELSE "rest"
    /\ UNCHANGED <<zone, anchor, caught, slots, history>>

\* A drag released on the bottom with outward speed enters the band
\* on the next frame. Shrinking the range under a positive fling does
\* the same immediately. Growing it past a bottom spring stops it.
Motion(nextPhase,nextZone) ==
    /\ phase' = nextPhase /\ zone' = nextZone /\ tap' = FALSE
    /\ UNCHANGED <<anchor,caught,slots,history>>
Hit ==
    /\ phase = "fling" /\ anchor - history[Count].pixel = 64
    /\ Velocity(history[Count].tick) < 0 /\ Motion("spring",1)
Shrink ==
    /\ phase = "fling" /\ anchor - history[Count].pixel > 0 /\ Motion("spring",1)
Grow == /\ phase = "spring" /\ zone = 1 /\ Motion("rest",0)
Settle == /\ Moving /\ Motion("rest",0)

\* Explore past wrap, including a pause, reversal, catch and release.
Next ==
    \/ Down \/ Reset \/ Hit \/ Shrink \/ Grow \/ Settle
    \/ /\ Pressed
       /\ LET t == history[Count].tick IN
          \/ \E pause \in {0,8,9}, cancel \in BOOLEAN : Lift(t+pause,cancel)
          \/ /\ Count < Cap+2
             /\ \E y \in (IF Count = 1 THEN {-10, 2} ELSE {-74, -23, 12}) :
                   \E dt \in (IF Count = 1 THEN {1,8} ELSE {1}) : Move(t + dt, y)
Spec == Init /\ [][Next]_vars
========================================================================
