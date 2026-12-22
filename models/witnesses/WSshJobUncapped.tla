---------------------------- MODULE WSshJobUncapped ----------------------------
\* Reversed witness (nexus_ssh before re-23a887a4): the command wrote straight into its out file, so a job that wrote
\* without end (on vision, 2026-12-18, three jobs that tailed every ~/.nexus-jobs/*/out, their own among them) grew
\* it past any bound and filled the disk. OutBounded must reject it.
EXTENDS SshJob
=============================================================================
