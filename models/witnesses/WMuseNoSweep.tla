----------------------------- MODULE WMuseNoSweep -----------------------------
\* Reversed witness (the driver before MuseRoster.tla): at a host's start it read no roster and closed nothing, so a
\* child spawned before a restart keeps its root slot with no runtime to run it: Aurora's spawns refused
\* root_capacity_exhausted after the restarts of 2026-11-30. SlotsAreLive must reject it.
EXTENDS MuseRoster
=============================================================================
