---------------------------- MODULE WGrokBatchNoSweep ----------------------------
\* Reversed witness: a restore that marks the old driver's running tasks lost but leaves their child processes running
\* (they are in groups of their own, and only their stdin closes with the driver). NoOrphanChild must reject it.
EXTENDS GrokChildBatch
=============================================================================
