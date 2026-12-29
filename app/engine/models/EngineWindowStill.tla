--------------------------- MODULE EngineWindowStill ---------------------------
\* When the window host answers a frame with "nothing changed" (app/engine/window_host.cpp paint, Target::may_skip): the
\* picture is what its sources make of it, so with none of them changed since the frame on the screen, and no animation
\* running, that frame is this one. A frame drawn for something else (a picture asked for on a channel) is not on the
\* screen, and says nothing of what is.
EXTENDS Naturals

CONSTANT Bug    \* "none", or the fault a witness plants

Sources == {"size", "legacy", "tree", "input"}

VARIABLES pending,     \* the sources changed since the frame on the screen was drawn
          animating,   \* an animation is running
          onScreen,    \* a frame of the window's is on the screen
          moving,      \* an animation was running in the last frame drawn: its last step may be still to draw
          op, drawn,   \* the last step, and what a frame came to: "none", "drawn" or "unchanged"
          was          \* the first four before it, for the rules
vars == <<pending, animating, onScreen, moving, op, drawn, was>>
Before == was' = [pending |-> pending, animating |-> animating, onScreen |-> onScreen, moving |-> moving]

Init == pending = {} /\ animating = FALSE /\ onScreen = FALSE /\ moving = FALSE /\ op = "init" /\ drawn = "none"
        /\ was = [pending |-> {}, animating |-> FALSE, onScreen |-> FALSE, moving |-> FALSE]

Change(s) ==
    /\ pending' = pending \cup {s}
    /\ op' = s /\ drawn' = "none"
    /\ UNCHANGED <<animating, onScreen, moving>>

Animate(on) == animating' = on /\ op' = (IF on THEN "animate" ELSE "settle") /\ drawn' = "none" /\ UNCHANGED <<pending, onScreen, moving>>

\* What the host looks at; a fault forgets one of them.
Seen == IF Bug \in Sources THEN pending \ {Bug} ELSE pending
Still == onScreen /\ Seen = {} /\ (~animating \/ Bug = "animation") /\ (~moving \/ Bug \in {"last_step", "animation"})

\* A frame for the screen; `may` is whether core can be told that nothing changed (interface minor 1, the same size).
Frame(may) ==
    /\ op' = IF may THEN "frame" ELSE "frame_must"
    /\ drawn' = IF may /\ Still /\ Bug # "always" THEN "unchanged" ELSE "drawn"
    /\ onScreen' = TRUE
    /\ pending' = IF drawn' = "drawn" THEN {} ELSE pending
    /\ moving' = IF drawn' = "drawn" THEN animating ELSE moving
    /\ UNCHANGED animating

\* A picture for something else: what is on the screen is no longer known to be the last one drawn, so the next is drawn.
Aside == op' = "aside" /\ drawn' = "none" /\ onScreen' = FALSE /\ UNCHANGED <<pending, animating, moving>>

Next == /\ Before
        /\ \/ \E s \in Sources : Change(s)
           \/ \E b \in BOOLEAN : Animate(b) \/ Frame(b)
           \/ Aside
Spec == Init /\ [][Next]_vars

TypeOK == pending \subseteq Sources /\ animating \in BOOLEAN /\ onScreen \in BOOLEAN /\ drawn \in {"none", "drawn", "unchanged"}

\* The screen is never left with an old picture.
NeverStale == drawn = "unchanged" => (was.pending = {} /\ ~was.animating /\ ~was.moving /\ was.onScreen)
\* And a still window draws nothing.
StillDrawsNothing == (op = "frame" /\ was.onScreen /\ was.pending = {} /\ ~was.animating /\ ~was.moving) => drawn = "unchanged"
=============================================================================
