-------------------------- MODULE WSupOwedWorkLost --------------------------
\* Reversed witness: a recovery owed for work is lost when the server goes away. The mark a stop keeps is the open
\* turn alone (KeepsOwedWork <- NoKeepsOwedWork, as the code before 2026-11-30, found by the agents soak): a driver
\* that fails while its AI works owes a recovery in memory, the server stops or crashes before the backoff runs it,
\* and the next server never tells the AI to go on. OwedWorkSurvives must reject it.
EXTENDS MCSupervisor
=============================================================================
