--------------------------- MODULE WSignInStrayForwards ---------------------------
\* Reversed witness: a window's gate that sends up the first request it gets, whatever its path or state (a favicon, a
\* stray tab, a page of another flow: SignIn's StrayForwards). Claude Code's listener aborts the whole login on a wrong
\* one, so the gate must send only the matching callback: GateForwardsOnlyMatching must reject BrokenSpec.
\*
\* With the same gate the server's own check still holds (HostileSpec, WSignInStrayHostile.cfg, which must pass): it
\* replays only the callback whose state matches, once. Two servers that break it, each rejected by
\* CallbackOnlyMatching, show that check is what holds it: ReplayAny replays every callback for a running flow, whoever
\* sent it and whatever its state (WSignInReplayAny.cfg); NoMatchCheck keeps every rule of CallbackCorrect but the
\* state's (WSignInNoMatchCheck.cfg).
EXTENDS MCSignIn

ReplayAny(m) == IF flow[m.id].st \in Running THEN Replay(m) ELSE CallbackCorrect(m)

NoMatchCheck(m) ==
    IF flow[m.id].st = "waiting" /\ flow[m.id].opener = m.c
    THEN Replay(m)
    ELSE /\ log' = {[id |-> m.id, event |-> "late"]} /\ UNCHANGED <<flow, cbs, proc, badcb>>

Hostile == WindowNextWith(Redirect, LAMBDA c : StrayWith(StrayForwards, c))
BrokenSpec == Init /\ [][ServerNextWith(Need, Receive, Print, Timeout) \/ Hostile]_vars
HostileSpec == BrokenSpec
ReplayAnySpec == Init /\ [][ServerNextWith(Need, LAMBDA m : ReceiveWith(ClaimCorrect, OpenedCorrect, ReplayAny, m),
                                           Print, Timeout) \/ Hostile]_vars
NoMatchCheckSpec == Init /\ [][ServerNextWith(Need, LAMBDA m : ReceiveWith(ClaimCorrect, OpenedCorrect, NoMatchCheck, m),
                                              Print, Timeout) \/ Hostile]_vars
=============================================================================
