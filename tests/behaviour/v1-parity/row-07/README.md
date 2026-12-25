# v1 parity acceptance test, PORTS row 7: Muse images

Drives v2's Muse `HarnessAdapter` (`app/drivers/adapters.cpp`: `encode_initialize`, `encode_session_open`,
`encode_turn_start`, `encode_steer`) with `tests/fixtures/v1-parity/row-07/cases.json` and compares each wire message
with v1's (main 01058c7a, #1747). Prints PASS/FAIL per check; exits 1 if any fail.

Expected on v2 at 2542e007f (read from the source, not run; not yet wired into the build, see CMakeLists.txt):

| case | check | expected |
|---|---|---|
| prompt-fresh, prompt-resumed | input = text, then MSP image part (mediaType, base64Data, width, height) | PASS (v2 already encodes it) |
| prompt-fresh, prompt-resumed | `displayText`, `commandId` | FAIL: v2 turn/start sends neither |
| steer-different-paste | input = steer text, then its own image part | PASS |
| steer-different-paste | `commandId` | PASS |
| steer-different-paste | `expectedTurnId` | FAIL here: v2 names the turn once Muse has answered its turn/start, and this rig answers none |
| session-serves-mcp | initialize asks `sessionMcp`; session/start has `config.mcpServers.nexus` (stdio, `nc -U`, `lineDelimitedJson`) | FAIL: v2 sends no MCP config to Muse; `include_mcp` is ignored for Muse |
| mcp-image-through-spill-and-reconnect, mcp-path-is-not-a-paste | MCP reply keeps the image block after the capped text, then the reconnect note | FAIL by name: no v2 Muse session tool server exists to drive |
