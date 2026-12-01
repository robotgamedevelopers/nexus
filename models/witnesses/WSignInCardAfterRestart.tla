------------------------- MODULE WSignInCardAfterRestart -------------------------
\* Reversed witness, the old behaviour (before 2026-11-30): at a start or a restart the server mints a flow, and so
\* shows a sign-in card, for every account it does not hold signed in, though its vendor refused nothing and nobody
\* asked: Need without Due. NoCardWithoutRefusal must reject it (the owner: "Stop false signing in please").
EXTENDS MCSignIn

BrokenSpec == Init /\ [][ServerNextWith(LAMBDA a : NeedWith(LAMBDA x : LiveOf(x) = {} /\ held[x] = None /\ ~ask[x], a),
                                        Receive, Print, Timeout) \/
                         WindowNextWith(Redirect, Stray)]_vars
=============================================================================
