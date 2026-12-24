-------------------- MODULE WCoreToggleEveryShowMoves --------------------
\* Reversed witness: every show animates, not only the hotkey's. OnlyTheHotkeyVeilsToAnimate must reject it.
EXTENDS CoreToggleMotion

BrokenShow(hotkey, timed) ==
    /\ CASE phase = "out" -> phase' = "in" /\ UNCHANGED <<onScreen, level, animate>>
         [] ~onScreen -> phase' = "veiled" /\ onScreen' = TRUE /\ level' = 0 /\ animate' = timed
         [] OTHER -> UNCHANGED <<phase, onScreen, level, animate>>
    /\ Did("show", hotkey, timed)

BrokenSpec == Init /\ [][NextWith(BrokenShow, Reveal, Frame)]_vars
=============================================================================
