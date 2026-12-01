------------------------- MODULE WToolLinkStale -------------------------
\* Reversed witness: a driver that takes the answer to any of its reconnect requests as the answer to the latest. A
\* request answered "reconnected" whose answer is read after a newer drop closed the connection again puts the link
\* up over the closed connection, and a refusal of the newer request, no longer awaited, is passed over. Known must
\* reject it.
EXTENDS ToolLink
=============================================================================
