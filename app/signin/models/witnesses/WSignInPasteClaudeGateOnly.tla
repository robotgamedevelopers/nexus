----------------------- MODULE WSignInPasteClaudeGateOnly -----------------------
\* The design before the paste page: a window on another machine answers a Claude flow only by its gate's redirect,
\* never a code (no window is told a code is wanted). A phone or tablet's browser never brings that redirect back
\* (Redirect is for windows on the server's machine), so with one remote window the account is never signed in:
\* NeverSignedIn holds, where MCSignInPasteClaudeRemote.cfg shows the paste page violates it (signs in).
EXTENDS SignInPaste

NoCode(m) == FALSE

GateOnlySpec == Init /\ [][ServerNextWith(NoCode) \/ WindowNextWith(LAMBDA c : TRUE)]_vars
=============================================================================
