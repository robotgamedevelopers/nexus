---------------------- MODULE WCoreToggleStaleFrame ----------------------
\* Reversed witness: a show is seen before nexus's own frame is on the window. VeiledIsDark must reject it.
EXTENDS CoreToggleMotion

BrokenShow(hotkey, timed) == ShowWith(hotkey, timed, 1)

BrokenSpec == Init /\ [][NextWith(BrokenShow, Reveal, Frame)]_vars
=============================================================================
