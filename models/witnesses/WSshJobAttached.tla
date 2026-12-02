---------------------------- MODULE WSshJobAttached ----------------------------
\* Reversed witness (nexus_ssh before SshJob.tla): the command was the ssh call itself, so a call that ended before the
\* command did (its 600 s, the harness's deadline, a dropped connection) ended it too: Johnny's build, 2026-12-01, came
\* back "The call did not finish." with the remote make gone. EndsOnlyByItself must reject it.
EXTENDS SshJob
=============================================================================
