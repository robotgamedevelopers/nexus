---------------------------- MODULE WWatchExecRace ----------------------------
\* Broken TerminalWatch (the pre-fix exec race, window_terminal on the nightly, 2026-12-03): a group's arguments are
\* read only when the group is new, so a poll that reads a forked job before its exec (still the shell's arguments: no
\* session) keeps that answer for the whole session, and the tab never shows the session.
EXTENDS TerminalWatch

OnceNeedsArgs(s, g) == s.seq = 0 \/ g # s.group

BrokenNext == NextWithPoll(FrameStartWith(OnceNeedsArgs), FrameCommit, PollStartWith(OnceNeedsArgs), PollCommit)

BrokenSpec ==
    /\ Init
    /\ [][BrokenNext]_vars
    /\ WF_vars(Exec)
    /\ WF_vars(FrameCommit)
    /\ WF_vars(PollStartWith(OnceNeedsArgs))
    /\ WF_vars(PollCommit)
    /\ WF_vars(FrameTake)

=============================================================================
