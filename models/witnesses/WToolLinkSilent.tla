------------------------ MODULE WToolLinkSilent ------------------------
\* Reversed witness (the driver before 2026-12-03): it handled Muse's forfeit and its own side's drop, but passed over
\* the end of a connection the harness closed with no notice (project_tools.serve: `except ConnectionError: pass`, and
\* an end of stream answered by nothing), so the link said up over a closed connection, and a host kept or parked
\* between turns (Antigravity parks after every turn) carried the dead tools into every later turn. Known must reject it.
EXTENDS ToolLink
=============================================================================
