------------------------- MODULE WCreditsModelKept --------------------------
\* Reversed witness: a /model to another model keeps the model limit's hold ("modelkept": Hub::set before it, which
\* refused the change while the choice was pending), so the work waits on a model the session no longer uses.
\* HoldOnItsModel must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("modelkept") /\ Bounded']_vars
BrokenModelKept == HoldOnItsModel
=============================================================================
