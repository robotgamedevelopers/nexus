# v1 parity fixture: `nexus_asked`

v1's behaviour for `nexus_asked` (show the open round, answer it, round names, refusals), as data, from release
v1.0.80 (`6f6b54693`). The v2 acceptance test that drives v2's MCP surface with it is
`tests/behaviour/v1-parity/asked/asked_parity_test.cpp`. All names, ids, builds and times are invented.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

## Files

- `cases.json`: `tool` (v1's MCP listing: description and inputSchema, from `drivers/rpc/nexus_rpc/tools.json:1081-1119`)
  and `scenarios`, 6 of them, 43 calls. Each scenario names a `seed` and a list of steps. A step is one `tools/call` of
  `nexus_asked` by the AI `ai` at `now_ms` (Unix ms, UTC), with the exact reply: `isError` and `content[0].text`.
  `layer` says which side of v1 answered an error (`driver`: refused before anything is sent; `server`: the house);
  `source` cites the main lines the case comes from. `{"restart": true}` is a new server over the same house directory.
  An argument `{"$repeat": [s, n]}` is `s` repeated `n` times.
- `seeds/<name>/asked/...`: a house directory as v1 keeps it (`<server dir>/house`, `src/server/house.h:11-13`):
  one file per round, `nexus-house-asked 1` then tab-separated `key=value` records (`kind=round`, `asked`, `answer`;
  `src/server/house.cpp:104-156,413-443`), plus `asked/started`. `null` seed is an empty house.
  - `one-open`: one round, `2026-12-08`, asked weekly, nobody has answered.
  - `two-rounds`: `2026-12-01` (wren answered good and love, with an escaped newline and backslashes) and the open
    `2026-12-08`; three files whose names are not rounds (`notes`, `2026-12-0`, `2026-12-08-`), each with a foreign
    first line, which v1 skips unread (`validRound`, `house.cpp:63-74,414`).
  - `suffix`: `2026-12-15` and a second round the same day, `2026-12-15-2` (after a build), open.
  - `foreign`: a round file with a foreign first line: v1 keeps no house at all (`house.cpp:375-381,415`,
    `server.cpp:819-824`).
- `oracle/`: checks `cases.json` against v1 itself (main's `house_tool.house_fields` for the driver side, main's
  `House` through `v1_house_cli.cpp` for the server side). Run on a bench, never on the Studio:
  `c++ -std=c++20 -I <main>/src oracle/v1_house_cli.cpp <main>/src/server/house.cpp <main>/src/server/sha256.cpp -o cli`
  then `python3 -I oracle/check_v1.py <main> ./cli`. At v1.0.80 (2026-12-22, hulk): `43 steps, 0 mismatched`.

## What v1 does (and where)

| Behaviour | main source |
|---|---|
| Listing: description, `action` enum show/answer (required), `round` pattern, `good`/`comfortable`/`love` maxLength 16384, no other fields | `drivers/rpc/nexus_rpc/tools.json:1081-1119` |
| Driver checks, in order: unknown field, action, round, good, comfortable, love, at least one; refused before anything is sent | `drivers/claude/src/house.ts:335-386`, `drivers/rpc/nexus_rpc/house_tool.py:266-325` |
| A refusal or a server error is `isError: true` with the words; a receipt is `isError: false` | `drivers/claude/src/house.ts:73-76,510-516` |
| `show`, no round yet: `No round has been asked yet. When one is, you get the three questions as a message.` (not an error) | `src/server/house.cpp:525` |
| `show`: `Round <id>, asked <YYYY-MM-DD HH:MM UTC> (<why>):`, the three questions numbered, then your answer (each field cut at 600 bytes, newline/tab as a space, `(not answered)` when empty) or how to answer, then your answer last round if you gave one | `src/server/house.cpp:32-40,265-272,524-542`, `src/server/house.h:68-72` |
| `answer` refusals: no round open; not the open round (name cut at 20 bytes); all blank; past 16384 bytes or a NUL | `src/server/house.cpp:544-555` |
| `answer` receipt; answering again replaces only the fields given (blank ones are not kept) | `src/server/house.cpp:556-570` |
| The open round is the last by time asked; a second round the same day is `<day>-2` | `src/server/house.cpp:441-443,573-576` |
| No house (it did not read): every call `This server keeps no house (its log says why).` | `src/server/server.cpp:819-824,2184-2189` |

## Decisions

- The driver-side words are the Claude driver's and the Python driver's, which agree on every case here
  (`drivers/rpc/test_house_tool.py:116-140`, `drivers/claude/test/unit/house.test.ts:105-181`). Cases where they
  differ were left out: `action: null` or `true` (TypeScript says `""`/`true`, Python `None`/`True`).
- The round message nexus sends each AI (`roundMessage`, `house.cpp:597-626`) and the schedule (`pass`) are not
  `nexus_asked`'s MCP surface; they belong to the house's delivery and are not in this fixture.
- The write failure `Not kept: ...` (`house.cpp:560-561`) needs a failing disk and is left out.
- The harness an answer records is not user-visible through the tool and is not checked.
