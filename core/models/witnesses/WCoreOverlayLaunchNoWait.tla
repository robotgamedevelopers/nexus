---- MODULE WCoreOverlayLaunchNoWait ----
\* Reversed witness: nothing stands in for settings that never come. AlwaysConfigured must reject it.
EXTENDS CoreOverlayLaunch

BrokenSpec == Init /\ [][NextWith(Settings, FALSE)]_vars /\ WF_vars(Ask) /\ WF_vars(TimeUp)
====
