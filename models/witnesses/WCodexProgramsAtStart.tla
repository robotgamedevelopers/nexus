------------------------ MODULE WCodexProgramsAtStart ------------------------
\* Reversed witness (the driver before CodexPrograms.tla): it counted every command from its item/started, so each
\* command Stella ran, almost all ending within their call, was a cell at the scanner's right end for the moments it
\* ran (Glenn, 2026-12-01: "phantom flashes of cells in the knight rider bar for a few frames").
\* ForegroundNeverCounted must reject it.
EXTENDS CodexPrograms
=============================================================================
