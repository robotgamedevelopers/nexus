------------------------ MODULE WSpawnSlotsLost ------------------------
\* Reversed witness: a driver that tells the AI a slot is free only in a running turn, and drops the line when the
\* slot frees between turns. Known must reject it.
EXTENDS SpawnSlots
=============================================================================
