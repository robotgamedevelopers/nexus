------------------------ MODULE WSpawnSlotsUnseen ------------------------
\* Reversed witness: the driver of this change's third round, which owed the AI the stuck line at a host's start from
\* its read of the session's log alone (the turn count gone down, or a count of admissions never started), and so said
\* that a spawn had failed with the conflict on a host where none had. SaidOnSight must reject it.
EXTENDS SpawnSlots
=============================================================================
