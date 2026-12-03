------------------------ MODULE WSpawnSlotsDeaf ------------------------
\* Reversed witness (the driver before SpawnSlots.tla): it read past Muse's root_capacity_exhausted, so the AI got no
\* readout and no word when a slot freed, and polled all evening of 2026-11-30. Known must reject it.
EXTENDS SpawnSlots
=============================================================================
