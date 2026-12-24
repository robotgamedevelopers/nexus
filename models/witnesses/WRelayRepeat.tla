---------------------------- MODULE WRelayRepeat ----------------------------
\* A poll reports the same cut batch twice. A set of reports would hide this error.
EXTENDS RelayLife

BrokenNext == (Next /\ ~Tell) \/ TellWith(Pending \o Pending)
BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
