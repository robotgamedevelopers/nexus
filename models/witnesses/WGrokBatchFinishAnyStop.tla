---------------------------- MODULE WGrokBatchFinishAnyStop ----------------------------
\* Reversed witness (the runner before 2026-12-17): _run_grok_worker_acp returned the child's text as its result
\* whatever ended its turn, so a child whose turn Grok cancelled over one refused call (PermissionRejected) was
\* "finished" with only its opening plan in it (Johnny: 56 of 66 tasks). FinishedOnlyOnEndTurn must reject it.
EXTENDS GrokChildBatch
=============================================================================
