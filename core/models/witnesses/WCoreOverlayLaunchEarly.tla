---- MODULE WCoreOverlayLaunchEarly ----
\* Reversed witness: the shipped hotkey is registered before the settings come. NothingBeforeSettings must reject it.
EXTENDS CoreOverlayLaunch

Early == from = "none" /\ "A" \notin taken /\ held = "none" /\ held' = "A" /\ UNCHANGED <<asked, wait, from, wanted, taken, did>>
BrokenSpec == Init /\ [][Next \/ Early]_vars
====
