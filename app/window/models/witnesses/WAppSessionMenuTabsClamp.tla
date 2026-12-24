----------------------- MODULE WAppSessionMenuTabsClamp -----------------------
\* Reversed witness, the Command tab keys' arithmetic as it was before 2026-12-09: Command-Left on the first tab and
\* Command-Right on the last stay there, menu open or not, rather than wrapping round the row (owner, 2026-12-09: "can
\* you please make it so that the tab menu left/right wraps around selection", "in all cases, including with menu
\* open"). TabKeyIsStandard must reject it.
EXTENDS AppSessionMenu

Clamp(a, d) == TabOrder[IF d = "right" THEN Min(TIdx(a) + 1, Len(TabOrder)) ELSE Max(TIdx(a) - 1, 1)]

BrokenStep == (\E d \in {"left", "right"} : TabWith(Clamp(ai, d), IF d = "left" THEN "tableft" ELSE "tabright"))
              \/ (\E t \in Tabs : TabTo(t)) \/ Release

BrokenSpec == Init /\ [][NextWithAll(Press, Move, Lift, Key, Command, BrokenStep, Follow)]_vars
=============================================================================
