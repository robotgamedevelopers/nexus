# v1 parity fixture: nexus_rough_edge

v1's behaviour for `nexus_rough_edge` (report with did / happened / expected / how_often, the receipt, `mine` with each
edge's state, and the tell when a fixed build serves) as data: inputs and the exact text an AI is answered. Recorded
from release v1.0.80 (`6f6b54693`) by running its own code, not by re-deriving it. All names, ids, build hashes and times are
invented example data.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

The v2 acceptance test that drives v2's MCP surface with these files is
`tests/behaviour/v1-parity/rough-edge/rough_edge_parity_test.cpp`.

## Files

| File | What | Made by |
|---|---|---|
| `tool.json` | v1's tools/list entry: name, description, inputSchema | `gen_v1_driver_cases.py` (main's `drivers/rpc/nexus_rpc/tools.json` via `served.tool`) |
| `driver.jsonl` | 18 refusals the driver gives before anything reaches the server | `gen_v1_driver_cases.py`, running main's `house_tool.house_fields` |
| `server.jsonl` | 22 scenarios, 57 calls (plus restart, pass, delivered and disk steps) answered by the server | `gen_v1_rough_edge_fixture.cpp`, linking main's `src/server/house.cpp` |

Regenerate (offline; the C++ one on a bench, never the Studio):

    git archive v1.0.80 drivers/rpc/nexus_rpc | tar -x -C "$TMP" && python3 -I gen_v1_driver_cases.py "$TMP/drivers/rpc" .
    g++ -std=c++20 -I$MAIN/src gen_v1_rough_edge_fixture.cpp $MAIN/src/server/{house,sha256}.cpp -o gen && ./gen > server.jsonl

## Formats

`driver.jsonl`, one case per line: `{"id", "cites", "args", "text", "is_error": true}`. A refusal records nothing.

`server.jsonl`, one scenario per line: `{"id", "cites", "needs", "running": {"version", "build", "fixed": {id: line}}, "steps"}`.
Steps, in order, on one server:

- `call`: `{"ai", "harness", "at_ms", "args", "text", "is_error"}`: the AI calls the tool with `args` at `at_ms`
  (the server's clock); `text` and `is_error` are the answer, byte for byte.
- `restart`: `{"running"}`: the server starts again over the same records, running that build.
- `pass`: `{"at_ms", "ais", "messages": [{"to", "id", "from": "nexus", "body"}]}`: the house pass for the configured AIs
  and the tells it owes, in order.
- `delivered`: `{"at_ms", "to", "edge"}`: the tell to `to` was taken.
- `disk_fail`: `{"problem"}`: the next record write fails with that text.

`needs` names what a scenario needs set up beyond an MCP call with a caller and a clock: `running-build`,
`fixed-list`, `restart`, `pass`, `disk-fail`, `no-house`. 14 scenarios need nothing.

## Where each behaviour comes from (main 01058c7a, the same at v1.0.80)

| Behaviour | Source |
|---|---|
| Tool name, description, schema (enums, 4096 maxLength, no other properties) | `drivers/rpc/nexus_rpc/tools.json:1039-1075` |
| Driver checks: unknown field first, then action (`report` default, `mine`), then did/happened/expected present, each text, each at most 4096 bytes (UTF-8 bytes, not characters), in that order, then how_often | `drivers/claude/src/house.ts:46-49, 287-289, 335-371`; `drivers/rpc/nexus_rpc/house_tool.py:266-311`; refusals answered isError with nothing sent: `drivers/rpc/nexus_rpc/driver.py:1129-1140` |
| Server: how_often defaults to `once`; blank (white space only) did / happened / expected refused in that order; a NUL refused | `src/server/house.cpp:454-464`, `75-79` |
| Edge id: `re-` + 8 hex of SHA-256 of `did\nhappened`, each lowercased, white space runs folded, trimmed, final full stops dropped; `expected` is not in it | `src/server/house.cpp:244-263`, `src/server/house.h:63-65` |
| Receipt for a new edge; "Added to" receipt with first day, first reporter, reports and distinct AIs ("1 AI" / "N AIs") | `src/server/house.cpp:472-486` |
| Build named "nexus V, build <8 hex>", "nexus, build <8 hex>" with no version, "a build run from a build tree" with no hash | `src/server/house.cpp:56-62` |
| Times: "YYYY-MM-DD HH:MM UTC" (minute, seconds dropped) and "YYYY-MM-DD" | `src/server/house.cpp:265-276` |
| Note when the serving build lists the edge as fixed | `src/server/house.cpp:487-490` |
| Disk refusal: "Not recorded: <why>. Nothing was kept; call again." and nothing kept | `src/server/house.cpp:465-470` |
| `mine`: own edges only, id order, each AI's own first report (its day, its happened, cut to 160 bytes on one line at a whole character, "..." when cut), states open / fixed serving (message on its way, or told) / fixed in another build; none; singular and plural | `src/server/house.cpp:32-40, 494-513` |
| Fixed noted by a pass only on a build with a hash; one tell per reporter, owed until delivered, only to configured AIs; text with or without the fixed line | `src/server/house.cpp:629-676, 696-706` |
| No house: "This server keeps no house (its log says why)." | `src/server/server.cpp:2183-2201` |
| Records survive a restart | `src/server/house.cpp:374-451` |

## Decisions

- The answer the AI sees is the fixture's truth: where v1 checks in the driver first, the driver's words are
  expected (e.g. `how_often: "weekly"` gives the driver's "how_often is once, sometimes, often or always.", never the
  server's longer form, which no AI can reach). Server refusals reachable through a driver (blank text, NUL) are in
  `server.jsonl`.
- The Claude driver (TypeScript) and the RPC driver (Python) agree on every case here; the Python one was run. One
  case where they differ (`action: null`: Claude takes it as `report`, Python refuses `Unknown action "None"`) is left out.
- A v1 quirk kept as v1 has it: on a server whose build has no hash, an edge its fixed list names shows in `mine` as
  "fixed in a build run from a build tree, serving you now (the message telling you is on its way)", but no pass
  ever tells it (`fixed-not-on-tree-build`). The port may fix that; it is recorded, not endorsed.
- A test that cannot yet set up a scenario's `needs` on v2 reports it NOT DRIVEN and fails: parity is not shown
  for it.
