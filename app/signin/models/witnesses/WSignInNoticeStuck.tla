------------------------- MODULE WSignInNoticeStuck -------------------------
\* Reversed witness: the window's sign-in notice as it was on main before 2026-12-01 (FrameHost::signInFeedback_, a
\* plain map): the person's key in the tab ends nothing, so "The sign-in to ... did not finish" stays on screen through
\* every prompt after it (the owner: "the notice about sign-in is stuck on my screen"); and a flow that ends with no word
\* (a login dropped with its account's link, a claim refused) leaves its "Signing in to ..." up. BrokenSpec must be
\* rejected by EndsOnAct; BrokenFlowSpec, whose key does end the notice but whose flows still end with no sweep, by
\* ProgressWhileRunning.
EXTENDS SignInNotice

Unswept(n, r) == n
Kept(n, t) == n

BrokenSpec == Init /\ [][NextWith(LAMBDA s, k : EndWith(Unswept, s, k), LAMBDA s : ActWith(Kept, s))]_vars
BrokenFlowSpec == Init /\ [][NextWith(LAMBDA s, k : EndWith(Unswept, s, k), Act)]_vars
=============================================================================
