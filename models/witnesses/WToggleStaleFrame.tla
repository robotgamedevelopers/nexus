-------------------------- MODULE WToggleStaleFrame --------------------------
\* Reversed witness: a show seen before nexus's own frame is drawn on the window, as AppKit's default order-in drew
\* the panel growing in before nexus's frame (2026-11-30). VeiledIsDark must reject it.
EXTENDS ToggleMotion

BrokenShow(hotkey, timed) == ShowWith(hotkey, timed, 1)

BrokenSpec == Init /\ [][NextWith(BrokenShow, Reveal, Frame)]_vars
=============================================================================
