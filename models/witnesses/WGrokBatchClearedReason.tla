---------------------------- MODULE WGrokBatchClearedReason ----------------------------
\* Reversed witness (the driver before grok_batch.turn_end, 2026-12-14): a turn that ended in an error cancelled its
\* children as "conversation cleared", which is not what happened. ReasonIsCause must reject it.
EXTENDS GrokChildBatch
=============================================================================
