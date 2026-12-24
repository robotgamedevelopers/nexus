------------------- MODULE WCoreOverlayHotkeyOnlyShows -------------------
\* Reversed witness: the hotkey always shows, so it never hides an overlay that is up with the keyboard. HotkeyHides must reject it.
EXTENDS CoreOverlay

BrokenHotkey == ~veiled /\ Show /\ Did("hotkey", "Show")

BrokenSpec == Init /\ [][NextWith(BrokenHotkey, Escape, Observe, KeyCheck, Switch, Reveal)]_vars
=============================================================================
