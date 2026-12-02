------------------------- MODULE WToolLinkDeaf -------------------------
\* Reversed witness (the driver before ToolLink.tla): it read past Muse's mcpServer/forfeited and never asked for a
\* reconnect, and let its own side's drop pass silently, so a Muse AI's every Nexus tool answered "MCP stdio connection
\* is closed" for hours on 2026-12-01, turn after turn on a host its sub-agents kept. Known must reject it.
EXTENDS ToolLink
=============================================================================
