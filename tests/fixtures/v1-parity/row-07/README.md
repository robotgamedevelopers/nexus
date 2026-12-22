# v1 parity fixture, PORTS row 7: Muse images on prompts, steers and MCP results

Row 7 of PORTS.md (v1.0.72, #1747, roadmap `t-fn-parity-images`): Muse image delivery on prompts, steers and MCP
results, with one typed input shared by turns and steers. v2 home: `app/drivers/adapters.cpp` (Muse `encode_steer`).

Source: release v1.0.80 (`6f6b54693`), lines at `main` `01058c7a` (v1.0.73); the change is `6fce5a641` (#1747). All data is synthetic: two invented PNGs
(1x1 and 2x1, from `drivers/rpc/test_muse_images.py:16-19`), invented ids (`session`, `turn`, `/fixture/mcp`,
`/work/answer`). Nothing secret, credential or remote.

`cases.json` holds the images (base64, media type, extent) and six cases. `"@pixel"` / `"@pair"` in an expected value
stand for that image's base64; `"<uuid7>"` means a fresh UUIDv7 that must be present (its value is not fixed).

| case | v1 behaviour | v1 source (git show 01058c7a:...; the same at v1.0.80) |
|---|---|---|
| prompt-fresh | turn/start `input` = `[text(instructions+"\n\n")] + [text(prompt)] + [image parts]`; `displayText` = prompt; `commandId` | `drivers/rpc/nexus_rpc/backends.py:2815-2835` (muse_prompt), `:2803-2812` (muse_input, muse_image); test `drivers/rpc/test_muse_images.py:60-63` |
| prompt-resumed | the same without the instructions part | `backends.py:2830-2831` (take_instructions); test `:61` |
| steer-different-paste | turn/steer params `commandId`, `sessionId`, `expectedTurnId`, `input` = muse_input of the steer text, with its own image | `backends.py:2743-2745`; test `:40-41, 64-65` |
| session-serves-mcp | initialize requests `sessionMcp`; session/start and session/resume carry `config.mcpServers.nexus` = stdio `nc -U <socket>`, `framing: lineDelimitedJson` | `backends.py:2683-2687, 2700-2702`; test `:58-59` |
| mcp-image-through-spill-and-reconnect | text over the 64 KiB answer cap is spilled to a file and its head names the file; non-text parts are kept in place; the unsaid reconnect note is appended as a last text part; one JSON line | `drivers/rpc/nexus_rpc/result_cap.py:26, 154-190` (cap: "Other parts are kept"), `tool_link.py:209-215` (with_note), `project_tools.py:1251-1252, 957`; test `:67-101` |
| mcp-path-is-not-a-paste | an `incoming/` path in tool output is not turned into an image | `docs/driver-protocol.md:326-329` ("The driver never interprets a path in tool output as a paste"); `result_cap.cap` returns the result unchanged under the cap (`:162-163`) |

Image part vocabularies differ on purpose: MSP turn input uses `mediaType`/`base64Data`/`width`/`height`; an MCP tool
result uses `mimeType`/`data` (`docs/driver-protocol.md:326-329`).
