-------------------------- MODULE WSecExecVaultFirst --------------------------
\* Reversed witness: the caller's vault is read before the store, so a vault value shadows the store's.
\* StoreFirst must reject it.
EXTENDS SecretsExecSource

VaultFirst(a, n) ==
    IF n \in vaultHas[a] THEN {Val(a, n)}
    ELSE IF n \in storeHas THEN {Val("store", n)}
    ELSE {}

BrokenSpec == Init /\ [][NextWith(VaultFirst, Lacked, Redact)]_vars
=============================================================================
