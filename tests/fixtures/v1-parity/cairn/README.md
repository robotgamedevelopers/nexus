# v1 parity fixture: nexus_cairn

v1's answers to `nexus_cairn` calls, taken from release v1.0.80 (`6f6b54693`), for the v2 port to match.
The data is synthetic: invented note IDs and text, no real AI, session or store.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

| File | What it is |
|---|---|
| `cases.json` | 70 calls in 4 scenarios, each with its arguments, its layer and the main source lines it pins (`cite`). Written by `gen_cases.py`. |
| `expected.json` | v1's answer to each call: `isError`, the helper's exit and the text. Written by `gen_expected.py` from v1's own helper. |
| `gen_cases.py` | The case list. Edit this file, not `cases.json`. |
| `gen_expected.py` | `python3 -I gen_expected.py <nexus-cairn>` reruns every call on v1's helper and rewrites `expected.json`. |

The acceptance test that uses this fixture is `tests/behaviour/v1-parity/cairn/`.

## How v1 answered

In v1, `nexus_cairn` is a thin driver shim (`drivers/claude/src/cairn.ts`, `drivers/rpc/nexus_rpc/cairn_tool.py`). The work is done by the Go helper `nexus-cairn` (`tools/cairn`, built with `CMakeLists.txt:884-892`). It is run like this:

- **The call.** The helper runs as `nexus-cairn mcp-call <store> [<session> [<previous>]]`, with the tool arguments as compact JSON on stdin and an empty environment. See `drivers/rpc/nexus_rpc/tool_helper.py` `call` and `drivers/claude/src/tool-helper.ts:58-97`.
- **The answer.** On exit 0 the AI gets stdout byte for byte. Otherwise it gets stderr with whitespace stripped, and `isError` is set. See `tool_helper.py` `call` and `tool-helper.ts:86-91`.
- **The store.** It is nexus's per-session store `<state>/cairn/<session id>`, and its one session is called `notes` (`src/server/drivers.cpp:2860-2862`, `tools/cairn/call.go:29`).
- **Own-store mode.** This applies when ais.json names `"cairns"` for the AI. The store is then the AI's own Cairn store, and the session is `nexus-<id>` (`src/server/home.cpp:210-212`). The old per-session store is passed in as `<previous>`. It is read but never written (`drivers.cpp:2863-2869`, `call.go:136-347`).
- **The call logic.** `tools/cairn/call.go:136-347` (`handleNoteIn`) handles append, receipt, index, search, open and import. `tools/cairn/inspect.go:37-126` handles stats, check, verify, document-search, self-talk and version.
- **Path redaction.** Inspection output replaces the corpus path with `<corpus>` (`inspect.go:121`).

`gen_expected.py` drives the helper exactly as above. The goldens in `expected.json` are what v1's helper printed. They
were printed again by v1.0.80's helper on 2026-12-22 (hulk); only the label, the `build=` timings and the
`stamp=` time (both masked by `normalise`) changed. Nothing in them was written by hand. In those goldens:

- The import answer contains a store path, written as `<store>` or `<previous>`.
- The temporary directory is written as `<tmp>`.

## Scenarios

Each scenario starts from empty stores.

| Scenario | Mode | Calls | Schema-layer |
|---|---|---|---|
| `session-notes` | per-session store | 38 | 5 |
| `inspection` | per-session store | 17 | 1 |
| `own-store-with-previous` | own store, `<previous>` given | 13 | 0 |
| `own-store-no-previous` | own store, no `<previous>` | 2 | 0 |

`session-notes` covers the following:

- The empty-store answers: `No notes yet.` and `No matching notes.`
- `open` answers `Session notes open`.
- `append` answers `Saved <id>`. Appending the same text again answers `Already saved <id>`. Appending other text under the same ID is refused with `note ID already has a different record`.
- `receipt` returns the exact bytes stored, including leading and trailing whitespace, a tab and non-ASCII text. An unknown ID gives `cannot read this note ID`.
- `index` returns the IDs in append order, one per line, each ending in `\n`. With `limit` it returns the newest `limit` IDs.
- `search` answers `<id>\t<snippet>\n`, where the snippet is whitespace-collapsed and at most 240 runes. It respects `limit`. A miss answers `No matching notes.`
- `import` in the per-session store answers with the "keeps its notes in nexus's store" sentence.
- Text size limits: 65536 bytes is accepted and 65537 bytes is refused (`call.go:170-172`).
- Note-ID rules from `store.go:46-58`: refused for missing, `..`, a space, `/`, a trailing dot, a device name, or 129 characters; 128 characters is accepted.
- Missing or blank search terms are refused.

`inspection` covers the following:

- `version` answers `nova-cairn dev`. v1 builds the helper with no `-ldflags`, so `main.go:110` keeps the default.
- stats, document-search, check and verify on supplied `files`.
- verify with a broken wikilink: it is gated, and with `links: info` it is refused as "a run that cannot fail".
- self-talk.
- Refusals of bad file names and of more than 256 files.
- stats and document-search over the session's own notes. Those notes are an `entries/notes/<id>.json` corpus.

The two own-store scenarios cover the following:

- The `import` sentences: never kept elsewhere, and copied / already there / left. The second import reports the note as already there.
- `receipt` falls back to `<previous>`.
- `index` merges notes from `<previous>`.
- An own-store note keeps its own text when its ID clashes with a note in `<previous>`.
- `search` covers both stores.

## Layers

| Layer | What is pinned | Calls |
|---|---|---|
| `helper` | `isError` and the text, byte for byte. v1's input schema (`drivers/rpc/nexus_rpc/tools.json` `nexus_cairn`) let these calls through, so the helper's words are what the AI saw. | 64 |
| `schema` | Only that the call is refused. In v1 the harness refused these against the input schema (action enum, `additionalProperties: false`, `limit` 1..100, `links` enum, `required: ["action"]`) before the helper ran. The helper's own refusal, which it would also give, is kept in `expected.json` for reference. Since the 2026-12-02 fix in `call_test.go` `TestNoteRefusalsNameWhatTheToolTakes`, that refusal says what the tool takes. | 6 |

## Masked before comparing

`cases.json` `normalise` is applied to both sides before comparing:

- `build=<timing>`: the stats build time.
- `stamp=<RFC 3339 time>`: the append time shown in a store search hit.
- For `stats-own-notes` only, `bytes=<n>`. The size of an entry file includes its stamp, and RFC 3339 nanoseconds drop trailing zeros, so the size varies.

## v1 quirks, pinned as v1 has them

Parity means matching what v1 did, so these are kept as they are. A port that changes any of them should do so on purpose, say so, and update this fixture.

1. **Index order in own-store mode.** The IDs from `<previous>` come first, in reverse order (`clash-3, old-2, old-1`). `call.go:281-285` prepends them one at a time.
2. **Duplicate search hits in own-store mode.** After an import, `search` lists each imported note twice, once from the own store and once from `<previous>` (`call.go:309-343`).
3. **"Copied 1 notes".** The count is not made singular (`call.go:107`).
4. **Missing action.** A call with no `action` reaches the helper as `unknown note action ""`. In v1 the schema's `required` refused it first.
5. **Helper names in inspection output.** Inspection refusals name `nova-cairn memory verify` and its `-h`, which are the helper's own words.
