--------------------- MODULE WSessionMenuEscapeStaysOnAI ---------------------
\* Reversed witness: Escape closes a menu that Left or Right moved to another AI and leaves that AI's tab selected,
\* instead of going back to the tab the menu first opened on. EscapeRestores must reject it.
EXTENDS SessionMenu

BrokenSpec == Init /\ [][NextWithAll(Press, Move, Lift, Key, Command, AIStep, FollowWith(FALSE))]_vars
=============================================================================
