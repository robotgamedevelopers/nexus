--------------------------- MODULE WSupBrokenStays ---------------------------
\* Reversed witness: a session that breaks stays broken. No failure is owed a recovery (Recovering <- NoRecovering,
\* as the code before 2026-11-30: Stella's resume failed overnight and her cursor stayed red until a person cleared it),
\* so a driver that exits, or a turn that ends in an error, shows the AI down at once, with no recovery run.
\* RedOnlyAfterRepeats must reject it.
EXTENDS MCSupervisor
=============================================================================
