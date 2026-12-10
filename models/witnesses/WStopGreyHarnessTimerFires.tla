--------------------- MODULE WStopGreyHarnessTimerFires ---------------------
\* Reversed witness: a timer the AI set in its harness's own process (a Claude Code cron, a /loop wakeup) kept through
\* the person's stop, which fires a turn of the harness's own while the AI is stopped (Glenn, 2026-12-10: "If the AI has
\* any tasks or timers set in their own harness for the session being stopped, they are cleared on /stop").
\* NoTurnWhileStopped must reject it.
EXTENDS StopGrey
=============================================================================
