------------------------ MODULE WToggleEveryShowMoves ------------------------
\* Reversed witness: every show animates, the hotkey's or not (a launch exception's, a restart's, a notification's).
\* OnlyTheHotkeyVeilsToAnimate must reject it.
EXTENDS ToggleMotion

BrokenShow(hotkey, timed) ==
    /\ CASE phase = "out" -> phase' = "in" /\ UNCHANGED <<onScreen, level, animate>>
         [] ~onScreen -> phase' = "veiled" /\ onScreen' = TRUE /\ level' = 0 /\ animate' = timed
         [] OTHER -> UNCHANGED <<phase, onScreen, level, animate>>
    /\ Did("show", hotkey, timed)

BrokenSpec == Init /\ [][NextWith(BrokenShow, Reveal, Frame)]_vars
=============================================================================
