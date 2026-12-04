------------------------- MODULE WSignInPasteClaudeBoth -------------------------
\* Reversed witness: the server takes a Claude flow's pasted code after its redirect was replayed, and replays a
\* redirect after its code went (each check forgets the other answer), so both reach `claude auth login`.
\* OneAnswerPerFlow must reject it.
EXTENDS SignInPaste

TakesAfterRedirect(m) ==
    LET i == m.id IN flow[i].st \in Running /\ flow[i].asked /\ ~flow[i].sent /\ flow[i].opener = m.c
ReplaysAfterCode(m) ==
    LET i == m.id IN Listens /\ flow[i].st = "waiting" /\ flow[i].opener = m.c /\ ~flow[i].replayed

BrokenSpec == Init /\ [][ServerNextWith2(TakesAfterRedirect, ReplaysAfterCode) \/ WindowNextWith(LAMBDA c : TRUE)]_vars
=============================================================================
