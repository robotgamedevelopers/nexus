------------------------ MODULE WSecExecVaultUnredacted ------------------------
\* Reversed witness: the output is redacted of the store's values only (the map the store decrypted), so a vault
\* value the command prints comes back to the AI. NoValueReturned must reject it.
EXTENDS SecretsExecSource

StoreOnlyRedact(printed, h) == printed \ {h[n] : n \in {m \in DOMAIN h : h[m][1] = "store"}}

BrokenSpec == Init /\ [][NextWith(Resolve, Lacked, StoreOnlyRedact)]_vars
=============================================================================
