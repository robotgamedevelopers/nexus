------------------------ MODULE WSupThrottleRecovers ------------------------
\* Reversed witness: a turn that ends in a rate limit or an overload is owed a recovery (OwesThrottle <-
\* YesOwesThrottle, as the code before 2026-11-30): nexus tries the turn again on top of the harness's own retries.
\* NoRecoveryForThrottle must reject it.
EXTENDS MCSupervisor
=============================================================================
