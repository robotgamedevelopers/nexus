----------------------------- MODULE WSupOwedBusy -----------------------------
\* Reversed witness: a recovery owed shows busy (OwedShowsBusy <- OwedBusy, as the code from 2026-11-30, #231, to
\* 2026-12-04): a driver that exits, or a turn that ends in an error, shows the AI busy through the recovery's backoff,
\* with nothing running. BrokenNeverBusy must reject it (Glenn, 2026-11-29: "if the session is broken, just make the
\* cursor red. the end.").
EXTENDS MCSupervisor
=============================================================================
