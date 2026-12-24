---- MODULE WCoreOverlayLaunchLosesOld ----
\* Reversed witness: a refused change leaves no hotkey at all. RefusalKeepsTheOld must reject it.
EXTENDS CoreOverlayLaunch

Loses(k) == /\ from # "none" /\ k # wanted /\ k \in taken /\ held' = "none" /\ did' = "kept"
            /\ UNCHANGED <<asked, wait, from, wanted, taken>>
BrokenSpec == Init /\ [][Next \/ \E k \in Keys : Loses(k)]_vars
====
