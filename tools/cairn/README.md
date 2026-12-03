# nexus Cairn
nexus packages the MIT-licensed store and BM25 search from `cmd/nova-cairn` in
`mas-bandwidth/nova-tools` at `07c6fed583b731a8b2c285d771136d761da68002`.
The driver invokes `mcp-call` with the store bound by nexus and passes the tool arguments on stdin.
See [the driver protocol](../../docs/driver-protocol.md) for the supported actions.
