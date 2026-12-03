--------------------------- MODULE WBusStageNoSpill ---------------------------
\* Reversed witness: the whole body held in memory as it decodes, never staged, as the server did until
\* 2026-11-30 (up to 32 MiB an inbox, and copied again to be put in place). MemBounded must reject it.
EXTENDS BusBodyStaging

BrokenNext == (\E k \in 1..MaxChunk : FeedAs(k, FALSE)) \/ End \/ Place \/ Ack \/ Cut \/ \E len \in Bodies : Next1(len)
BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
