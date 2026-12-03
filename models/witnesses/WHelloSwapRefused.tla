------------------------- MODULE WHelloSwapRefused -------------------------
\* Reversed witness: a server's floor raised to its own format (7) when the format rose only for what reads through,
\* past the 6 the release before it speaks: after a live server swap to release 5, the windows still on release 4 are
\* refused (told to update) though they would read the link at 6. SwapLinks must reject it.
EXTENDS Hello

WReleases == 1..5
WProto == [r \in WReleases |-> CASE r <= 2 -> 5 [] r <= 4 -> 6 [] OTHER -> 7]
WWFloor == [r \in WReleases |-> IF r <= 2 THEN 5 ELSE 6]
WSFloor == [r \in WReleases |-> IF r <= 4 THEN 1 ELSE 7]
WAdds == [r \in WReleases |-> CASE r = 1 -> {"send", "signin"}
                                [] r = 3 -> {"view", "takequeue"}
                                [] OTHER -> {}]
=============================================================================
