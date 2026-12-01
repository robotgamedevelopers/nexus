--------------------------- MODULE WMusePendingOnly ---------------------------
\* Reversed witness: a driver that closes at a host's start only the rows already recoveryPending. Muse's recovery
\* scan runs after session/resume answers, so the rows it has not folded yet still read running, and it never folds a
\* deferred spawn (accepted, never bound to a child session): either keeps its slot. StatusResolves must reject it.
EXTENDS MuseRoster
=============================================================================
