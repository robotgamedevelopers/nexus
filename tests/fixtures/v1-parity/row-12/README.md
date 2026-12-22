# v1 parity fixture: PORTS row 12 (v1.0.21, PR #1010 "Johnny's walls")

v1 behaviour at release v1.0.80 (`6f6b54693`; first recorded at main `01058c7a`), PR #1010 (merge `faa9628c3`, change
`0cf946381`). Every expected value was produced by calling main's own Python (`drivers/rpc/nexus_rpc`, extracted
with `git archive 01058c7a drivers/rpc`, and for `grok_tools_line.json` v1.0.80's) on synthetic inputs; the hub's C++
status answer was emulated byte for byte from the lines cited. No live server, no secrets.

| File | Cases | v1 source (main 01058c7a; the same at v1.0.80 unless a v1.0.80 line is named) |
|---|---|---|
| `grok_mcp_output.json` | 7 env cases, 3 other harnesses, 6 payload sizes | `drivers/rpc/nexus_rpc/account_runtime.py` 180-191 (`grok_mcp_output_bytes`), 215-220 (`process_env`, Grok only); `result_cap.py` 26-61 (`CAP`, `limits_from`); test `drivers/rpc/test_harness_tools.py` 75 |
| `refused_calls.json` | 16 (3 allowed: no line; 13 refused: named) | `drivers/rpc/nexus_rpc/driver.py` 49-71 (`refused_line`), 283 (printed to the server log); `project_tools.py` 35-64 (`permission`, gives the outcomes); test `test_harness_tools.py` 59 |
| `grok_tools_line.json` | 2 required sentences | v1.0.80 `drivers/rpc/nexus_rpc/driver.py` 38-42 (`GROK_TOOLS_LINE`, rewritten after 01058c7a by 71334bca5, v1.0.74), written by `gen_grok_tools_line.py` |
| `status_and_landed.json` | 7 driver queries, 4 hub answers, 3-step landed sequence | `drivers/rpc/nexus_rpc/bus_tool.py` 95-99, 101-103 (`STATUS_TEXT_LIMIT`, `STATUS_SET_REFUSAL`, `refusal`) and `status_line`; `src/sync/hub.cpp` 1039-1057 (200-byte cut, never mid-character, and its sentence); `src/sync/friend_notes.cpp` 294-301 (stuck and landed lines); tests `tests/store/durable_test.cpp` 1056, 1474 |

## What v1 does

1. **Grok's MCP result cut.** Grok cuts an MCP result at 20,000 bytes by default and spills the rest under GROK_HOME,
   where the AI's shell cannot read it. v1 sets `GROK_MAX_MCP_OUTPUT_BYTES` in Grok's environment (only Grok's) to
   2 x nexus's own answer limit (`NEXUS_TOOL_ANSWER` `answer=`, default 65536, so 131072), leaving room for JSON
   escapes. An unreadable `NEXUS_TOOL_ANSWER` falls back to the defaults. Net effect: a 30 KB result arrives at Grok
   **whole**; anything over 65536 is cut by nexus (head + spill-file note), never by Grok.
2. **Refused calls named.** When nexus refuses a harness permission request, the server log gets
   `nexus-rpc-driver: refused <name>[ for a sub-agent]: not a tool nexus serves to this session; the harness may end that agent's turn over it`.
   Name: `rawInput.tool_name`, else `toolCall.name`, else `toolCall.title`, else `an unnamed tool`; plus
   ` (sub-agent type <t>)` when `rawInput.subagent_type` is a string; control characters (0x00-0x1f, 0x7f) become
   spaces, then the name is cut to 160 characters. "for a sub-agent" when `toolCall._meta["x.ai/requestingSessionId"]`
   is a string differing from `sessionId`. The arguments are never shown. An allowed call (selected `allow_once` or
   `allow_always`) gives no line.
3. **Grok's startup line** says: "Only use_tool with listed names." and "A refused call can cancel all children. Tell
   workers too." (v1.0.80; at 01058c7a it said "Call no other tool (open_page): nexus refuses it and Grok ends that
   agent's turn, so tell each sub-agent.")
4. **Status text** takes any words and punctuation up to 65536 characters (blank and empty refused, with the
   status-specific refusal); the hub keeps the first 200 bytes as one line (tabs and newlines become spaces), never
   cutting inside a UTF-8 character, and its answer then adds
   ` It was <n> bytes, cut to its first <m>: friends read one line of at most 200 bytes.`
   **Landed notes:** a message once told stuck tells its sender `Your message <id> to <recipient> has now reached its turn.`
   once when it reaches a turn; one never told stuck says nothing.

## Note on the PORTS done check

The row's done check reads "A 30 KB tool result to Grok arrives cut at 20 KB with the cut marker". That is the
behaviour #1010 removed, not v1's: in v1 a 30 KB result arrives whole (fixture `payloads`, 30000). The fixture follows
v1; the done check should read "arrives whole; a result over nexus's answer limit is cut by nexus with its note".

Regenerate `grok_tools_line.json`: `python3 -I gen_grok_tools_line.py <v1.0.80 drivers/rpc/nexus_rpc/driver.py> <this dir>`.
The other three files: `python3 -I gen.py <main drivers/rpc> <this dir>` (generators were run from a scratch directory,
not kept in the tree; their logic is the case list above). Their answers are the same at v1.0.80 (the cited code is
unchanged, only moved).

