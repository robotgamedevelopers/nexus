----------------------------- MODULE WWakeGrey -----------------------------
\* Reversed witness (the rpc driver before the busy line): a host kept between turns goes unsaid, so once its count is
\* zero (Muse's sub-agent at resultReady, before Muse begins its own turn with the result; Codex holding a result of an
\* agent that ended in the turn) the server shows the AI grey while its harness still holds work it will wake the AI
\* with. GreyMeansStopped must reject it.
EXTENDS RpcWake
=============================================================================
