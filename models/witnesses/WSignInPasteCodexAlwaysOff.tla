---------------------- MODULE WSignInPasteCodexAlwaysOff ----------------------
\* A window that always says it is off the server's machine: a window on the machine starts Codex's device flow, and
\* the browser flow that works there (f484b8b8's) is lost. DeviceOnlyOffMachine must break.
EXTENDS SignInPaste

AlwaysOffSpec == Init /\ [][ServerNextWith(TakesCorrect) \/ WindowNextFrom(LAMBDA c : TRUE, LAMBDA c : TRUE)]_vars
=============================================================================
