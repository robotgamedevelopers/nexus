----------------------- MODULE WSupStaleNeverRetired -----------------------
\* Reversed witness: the code before the stale driver's retirement. A swap adopts the driver alive, and it is never
\* retired (RetiresStale <- NoRetiresStale in the config): it keeps running the build it started from, its code, its
\* tool schemas and the helpers it was told at its hello, for as long as it lives, idle or not (the studio, 2026-12-01:
\* fixes installed at 09:47 never reached four running AIs). StaleEventuallyFresh must reject it.
EXTENDS MCSupervisor
=============================================================================
