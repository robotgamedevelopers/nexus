------------------------- MODULE WWakeRefusalReaps --------------------------
\* Reversed witness (the rpc driver before 2026-12-18): a turn the harness refused alone, its process still up (Codex's
\* turn/completed with status failed: OpenAI's cyber_policy), reaped the host, so every sub-agent and background program
\* on it ended with the refused turn (Stella: ~60 at each of 7 refusals in a day). ResultsKept must reject it.
EXTENDS RpcWake
=============================================================================
