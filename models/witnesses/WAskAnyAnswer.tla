----------------------------- MODULE WAskAnyAnswer -----------------------------
\* Reversed witness (drivers/rpc/nexus_rpc/secret_tool.py Asker): a driver that resolves its open ask with any secret line, a late answer for an ask dropped at an earlier turn's end among them.
\* AnswerOwnAsk must reject it.
EXTENDS RpcAskSecret
=============================================================================
