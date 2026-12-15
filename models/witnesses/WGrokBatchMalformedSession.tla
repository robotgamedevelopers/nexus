---------------------------- MODULE WGrokBatchMalformedSession ----------------------------
\* Reversed witness (2026-12-14): the driver gave each child's session/new an McpServer entry that was not the shape
\* the harness takes (the parent's), so Grok refused every child ("worker failed: {'code': -32602, 'message': 'Invalid
\* params'}"). WorkersCanRun must reject it.
EXTENDS GrokChildBatch
=============================================================================
