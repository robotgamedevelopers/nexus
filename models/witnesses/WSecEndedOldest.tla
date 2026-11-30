----------------------------- MODULE WSecEndedOldest -----------------------------
\* Reversed witness: the server before an expired request was kept. Past Kept, the oldest ended request is forgotten
\* whatever it is, so an expired one still the newest of its account is forgotten and the person's late paste for it is
\* dropped as late. KeptAgrees must reject it.
EXTENDS SecretsEnded

Oldest(S, s) == IF Cardinality(S) > Kept THEN S \ {Min(S)} ELSE S

BrokenSpec == Init /\ [][NextWith(Oldest)]_vars
=============================================================================
