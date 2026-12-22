-------------------------- MODULE WWakeRecoverEnds --------------------------
\* Reversed witness (the server before 2026-12-18): the recovery of a turn that ended in an error ended the idle driver
\* to start a fresh one, even when the driver kept its harness's host for the agents running on it, so they ended with
\* it (Supervisor::recover's endQuietly; the driver's log: "ended at idle to recover the session"). ResultsKept must
\* reject it.
EXTENDS RpcWake
=============================================================================
