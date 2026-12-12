-------------------------- MODULE WVtNoListenTimeout --------------------------
\* The old clock only promises to time out transcription. A missing release can leave the microphone on.
EXTENDS VoiceTurn

BrokenSpec == Spec
              /\ WF_vars(phase = "transcribing" /\ Tick(TRUE) /\ UNCHANGED <<cues, unlocked>>)
              /\ WF_vars(SpeechDone /\ UNCHANGED <<cues, unlocked>>)
=============================================================================
