----------------------------- MODULE WBusStageCap -----------------------------
\* Reversed witness: a body past a cap refused as it decodes, as the 32 MiB limit did until 2026-11-30. The refusal
\* cuts the delivery, so the message stays on the bus and comes again, and is refused again: never delivered.
\* Delivered must reject it.
EXTENDS BusBodyStaging

Cap == 3
Refuse(k) == Fed + k > Cap /\ Fed + k <= n /\ ~ended /\ Cut
CappedProgress == (\E k \in 1..MaxChunk : Fed + k <= Cap /\ Feed(k)) \/ End \/ Place \/ Ack
BrokenNext == CappedProgress \/ (\E k \in 1..MaxChunk : Refuse(k)) \/ \E len \in Bodies : Next1(len)
BrokenSpec == Init /\ [][BrokenNext]_vars /\ WF_vars(CappedProgress)
=============================================================================
