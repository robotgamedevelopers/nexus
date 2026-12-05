------------------------ MODULE WEndedWorkLaterInMemory ------------------------
\* Reversed witness: newer evidence seen while a notice is in flight is kept in memory only (Supervisor::endedSeenLater_
\* at 4fab5a91), so a stop before the confirmation loses it. UpdatesKept must reject it.
EXTENDS EndedWork
Lost(f) == [s \in S |-> 0]
=============================================================================
