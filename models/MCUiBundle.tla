----------------------------- MODULE MCUiBundle -----------------------------
\* UiBundle.tla on two windows and three bundles: w1 takes every bundle, w2 is an older window build whose validator
\* refuses bundle 3 (a newer server's rules it cannot read). Every server and window build mix (sends, takes) is an
\* initial state.
EXTENDS UiBundle

MCWindows == {"w1", "w2"}
MCBundles == {1, 2, 3}
MCValid == [w \in MCWindows |-> IF w = "w1" THEN MCBundles ELSE {1, 2}]
=============================================================================
