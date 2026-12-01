------------------------ MODULE WUiAudioPrimedHeard ------------------------
\* Reversed witness: the session before 2026-11-30, told no renders at open, hears a fresh output's priming renders at
\* its first look, which starts the replays afresh: a cue on a device that starts and never runs is handed to a new
\* output for ever. CueSettles must reject it.
EXTENDS UiAudio

PrimedWorker == Want \/ OpenedWith(TRUE) \/ Take \/ Hear \/ LookDrained \/ LookQuiet \/ LookLost \/ Closed

PrimedSpec == Init /\ [][PrimedWorker \/ Output \/ Environment \/ Rest]_vars
    /\ WF_vars(Want) /\ WF_vars(OpenedWith(TRUE)) /\ WF_vars(Take) /\ WF_vars(Hear) /\ WF_vars(LookDrained)
    /\ WF_vars(LookQuiet) /\ WF_vars(LookLost) /\ WF_vars(Closed) /\ WF_vars(StartTone) /\ WF_vars(EndTone)
=============================================================================
