--------------------------- MODULE WSecEndedKeepExpired ---------------------------
\* Reversed witness: every expired request kept, the oldest of the rest forgotten. A later request of its account that
\* was stored is forgotten while the expired one stays, so the expired one looks the newest again and a stale late
\* paste would be stored over the later value. KeptAgrees must reject it.
EXTENDS SecretsEnded

KeepExpired(S, s) ==
    LET rest == {x \in S : s[x] # "expired"}
    IN IF Cardinality(S) > Kept /\ rest # {} THEN S \ {Min(rest)} ELSE S

BrokenSpec == Init /\ [][NextWith(KeepExpired)]_vars
=============================================================================
