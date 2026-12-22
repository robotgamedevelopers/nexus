--------------------------- MODULE WSecExecAnyVault ---------------------------
\* Reversed witness: a name the store lacks is taken from whichever AI's vault holds it, not only the caller's.
\* OwnVaultOnly must reject it.
EXTENDS SecretsExecSource

AnyVault(a, n) ==
    IF n \in storeHas THEN {Val("store", n)}
    ELSE {Val(b, n) : b \in {x \in AIs : n \in vaultHas[x]}}

BrokenSpec == Init /\ [][NextWith(AnyVault, Lacked, Redact)]_vars
=============================================================================
