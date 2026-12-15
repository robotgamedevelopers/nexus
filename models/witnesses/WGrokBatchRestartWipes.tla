---------------------------- MODULE WGrokBatchRestartWipes ----------------------------
\* Reversed witness (the driver before the ledger, 2026-12-14): the runner lived in the driver process's memory only,
\* so the restart after a crash (#2048) wiped every child batch and the AI's next status said "Tasks: none" for work
\* it had submitted. NoSilentLoss must reject it.
EXTENDS GrokChildBatch
=============================================================================
