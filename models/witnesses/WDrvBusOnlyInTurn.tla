------------------------- MODULE WDrvBusOnlyInTurn -------------------------
\* Reversed witness, the other way round: the rule the driver kept before, that a bus-send is written only while a
\* Nexus turn is open. The spec must break it: a turn the harness began itself, with no Nexus turn open (to deliver a
\* background agent's result), sends as the session after the last turn. TLC must find a state where OnlyInTurn
\* fails, or the send that was refused is still refused.
EXTENDS ClaudeDriver

OnlyInTurn == HasBus(wrote) => open # 0
=============================================================================
