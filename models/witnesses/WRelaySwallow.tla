---------------------------- MODULE WRelaySwallow ----------------------------
\* Reversed witness: actions are written to a relay as soon as it starts, before its Hello is read (the code before
\* t-win-hold-until-hello: wantsWrite with a relay live, in Hello). A relay that is missing or of another build then ends
\* with the actions, sign-in steps and secrets in them, and cuts them. NoSwallow (WRelaySwallow.cfg) and HeldUntilHello
\* (WRelayEarlyWrite.cfg) must reject it.
EXTENDS RelayLife

BrokenWrite == WriteWith(Live)
BrokenNext == (Next /\ ~Write) \/ BrokenWrite
BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
