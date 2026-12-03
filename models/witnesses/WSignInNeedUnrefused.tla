---------------------------- MODULE WSignInNeedUnrefused ----------------------------
\* Reversed witness: the server mints a flow for every account with no login it holds, at a start or a restart, before
\* its vendor refused anything in this run (the sign-in card after every restart that the owner called the bug,
\* 2026-11-30: "Stop false signing in please. That's the bug."). NeedOnlyAfterRefusal must reject it.
EXTENDS MCSignIn

NeedUnrefused(a) == NeedWith(LAMBDA x : LiveOf(x) = {} /\ held[x] = None /\ ~ask[x], a)

BrokenSpec == Init /\ [][ServerNextWith(NeedUnrefused, Receive, Print, Timeout) \/ WindowNextWith(Redirect, Stray)]_vars
=============================================================================
