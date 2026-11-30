------------------------- MODULE WProblemLinesGlobal -------------------------
\* Reversed witness: the window's problem line as it was on main before session isolation (view.problem alone): one
\* line for the whole window, drawn on whichever tab shows; selecting another tab keeps it, and an upload's failure
\* is written into it whichever tab shows. Selecting a tab after its neighbour's prompt was refused, or an upload
\* failing after the person moved on, draws one session's error on another's tab. DrawnIsOwn must reject it.
EXTENDS ProblemLines

Global(t) == [line |-> line, ptab |-> t, away |-> away]
GlobalFor(t, x) == [line |-> x, ptab |-> ptab, away |-> away]

BrokenSpec == Init /\ [][NextWith(LAMBDA t : SelectWith(Global, t), LAMBDA t, x : WriteForWith(GlobalFor, t, x))]_vars
=============================================================================
