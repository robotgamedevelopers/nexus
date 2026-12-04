----------------------- MODULE WSignInPasteCodexNoFlag -----------------------
\* A server that ignores the claim's flag: every Codex flow is the browser flow (f484b8b8's design alone), its
\* listener on the server's loopback. With one window, on another machine, the account is never signed in:
\* NeverSignedIn holds, where MCSignInPasteCodexRemote.cfg shows the flag's device flow violates it (signs in).
EXTENDS SignInPaste

Ignored(m) == Device

NoFlagSpec == Init /\ [][ServerNextWith3(TakesCorrect, ReplayCorrect, Ignored) \/ WindowNextWith(LAMBDA c : TRUE)]_vars
=============================================================================
