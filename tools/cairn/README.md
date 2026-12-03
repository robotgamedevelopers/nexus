# nexus Cairn
nexus packages the MIT-licensed store and BM25 search from `cmd/nova-cairn` in
`mas-bandwidth/nova-tools` at `07c6fed583b731a8b2c285d771136d761da68002`.
The driver invokes `mcp-call <store> [<session> [<previous>]]` with the store bound by nexus and passes the tool
arguments on stdin. With a session, the store is the AI's own nova-cairn store and the notes go into that session;
`<previous>`, the old per-session store, is read and never written, and `import` copies its notes in once
([one home](../../docs/one-home.md), "Cairns come home").
See [the driver protocol](../../docs/driver-protocol.md) for the supported actions.
