---------------------------- MODULE WSupSlowErrorRed ----------------------------
\* Reversed witness: a turn's error of code slow shown as a failed turn (SlowErred <- SlowErrAsFailure, the code before
\* 2026-12-12, which read it as a harness failure): red. SlowErrorNotRed must reject it.
EXTENDS MCSupervisor
=============================================================================
