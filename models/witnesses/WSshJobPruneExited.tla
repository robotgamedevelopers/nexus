--------------------------- MODULE WSshJobPruneExited ---------------------------
\* Reversed witness: a run that removes old jobs by the age of their exit, collected or not, removes one whose exit
\* code no call has brought home yet (a build that ended over a weekend). ExitNeverLost must reject it.
EXTENDS SshJob
=============================================================================
