---------------------------- MODULE WSecExecAskAll ----------------------------
\* Reversed witness: the vault is opened for every name asked, the store's too. VaultAskedOnlyForLacked must reject it.
EXTENDS SecretsExecSource

AskAll(want) == want

BrokenSpec == Init /\ [][NextWith(Resolve, AskAll, Redact)]_vars
=============================================================================
