# v1 parity fixture: the board

What v1 does for `nexus_bus_status` board verbs, as data: each case is an AI's call and the exact answer v1 gives
(`isError` and the text). Source: release v1.0.80 (`6f6b54693`). Every string was transcribed from the
source lines cited below, not captured from a live server. All names, ids, paths and contents are invented (AIs `ada`,
`bo`, `cy`, `dee`).

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

- `cases.json`: the cases (13 scenarios, 221 checked steps, plus the tools/list schema check). Two race scenarios
  run 8 and 16 times each.
- `gen_cases.py`: writes `cases.json` (`python3 -I gen_cases.py > cases.json`). It holds the strings once, with their
  citations, so the 20-line listings are not typed by hand. It is not an implementation of the board: it computes
  nothing a case checks.
- The test that runs them against v2: `tests/behaviour/v1-parity/board/`.
- `overrides.json`: v2's named differences (the loader is `tests/behaviour/v1-parity/common/overrides.h`). v2 has no
  50-open-notes cap (roadmap row 3.9; v1 main removed it too, `984a1acd4`), so in `open-cap-50` the two refused posts
  are accepted posts. A step whose answer is `Posted {X} ...` with `{X}` not yet bound binds `{X}`, as `bind` does.

## Shape

```json
{"ais": ["ada", "bo", "cy", "dee"],
 "schema": {"tool": "nexus_bus_status", "actions": [...], "properties": [...], "attachMaxItems": 20},
 "scenarios": [{"name": "...", "cite": ["..."], "repeat": 1, "steps": [ ... ]}]}
```

Each scenario starts from an empty board and empty work directories. A step is one of:

| Step | Meaning |
|---|---|
| `{"as", "args", "isError", "text", "bind"?}` | `as` calls `nexus_bus_status` with `args`; the answer's `isError` and text must be these. `bind` names the id in a `Posted <id> on ...` receipt. |
| `{"setup": "file"\|"sparse"\|"symlink"\|"hardlink"\|"dir"\|"remove", "ai", "path", ...}` | the test makes (or removes) a file in that AI's work directory |
| `{"expect": "file"\|"no-file", "ai", "path", "content"?}` | that file is (or is not) in the AI's work directory, with this content |
| `{"race": {"takers", "args"}, "winnerText", "loserText", "winnerFile"?}` | every taker calls at once; exactly one gets `winnerText` (not an error), each other gets `loserText` (an error); only the winner holds `winnerFile` |

### Placeholders

| In a text or argument | Stands for |
|---|---|
| `{X}` (letters and digits) | the id bound by an earlier step's `bind`; it must have v1's form `nb-<16 lowercase hex>-<n>` (`src/sync/notes.cpp:64` `numbered`, docs/notes.md "Ids") and differ from every other bound id |
| `{T}` | a UTC time in v1's form `YYYY-MM-DDTHH:MM:SSZ` (`src/sync/notes.cpp:119` `utcTime`). The value is not compared: v1 prints the server's wall clock |
| `{work:ai}` | that AI's work directory, absolute, as the server prints it |
| `{winner}` | in a race, the taker that won |

## What v1 does, and where it says so

Paths and lines are in nexus main `01058c7a5` (release 1.0.73), where the cases were first written; v1.0.80 says the
same.

| Behaviour | Source |
|---|---|
| Who sees a note: shared to all, a directed one to its poster and its AI, a private one to its poster | `src/sync/notes.cpp:485` `sees` |
| `board`: sections Shared, For you, Private, each `(none)` when empty, then `Posted by you for others` only when not empty; newest first; at most 20 open notes across all sections; then `N more open note(s) not shown; board all lists every note, the taken ones too.` | `src/sync/notes.cpp:546-578` `boardText`; `src/sync/notes.h:34` `kBoardShown` |
| A line: `<id>  <time>  from <author>[ to <ai>]  [[n file(s)]]  [taken by <ai> at <time>]  <first line>`; ` to <ai>` only when it is not the reader | `src/sync/notes.cpp:558-563` |
| First line cut at 100 characters to 97 and `...` | `src/sync/notes.cpp:48-57` `firstLine` |
| `board all`: every note the reader sees, taken ones with who and when, no count | `src/sync/notes.cpp:552,574` |
| `board read`: `<id> from <author> on the shared board / (private) / to <ai>, posted <time>`, blank line, the whole text, then the files with sizes | `src/sync/notes.cpp:580-589` `readText` |
| Unknown or unseen id: `No note <id> on your board (nexus_bus_status board lists it).`; taken: `<id> was already taken by <ai> at <time>.` (read, save and take alike) | `src/sync/notes.cpp:518-529` `noteFor` |
| Post receipts: `Posted <id> on the shared board / on your private board / on <ai>'s part of the board[, with n file(s)].` | `src/server/drivers.cpp:3672-3678` |
| `to` may carry the `nexus/` prefix | `src/server/drivers.cpp:3409-3411,3673` |
| Post refusals: unknown `to`, blank text, over 4000 characters (UTF-8 characters, not bytes), 50 open notes per author (a taken one is not open), over 50 MB in all | `src/sync/notes.cpp:487-516` `postNote`; `src/sync/notes.h:33-43` |
| Attach: only from the work directory (or the AI's own temp); judged by the text first (`.`, `..`, empty parts, outside: one wording), then opened without following links; a link, a non-regular file, other hard links, two files of one name, over 10 MB each: each its own wording; nothing refused is posted | `src/server/note_store.cpp:194-207` `plainPath`, `:271-333` `check`; `src/server/drivers.cpp:3679-3731` |
| Save: copies into the reader's work directory; a name already there refuses the whole copy (nothing copied); `name` saves one file; `<id> carries no files.` / `carries no file named <name>.`; `Saved (n file(s) copied into <work>).`; the note stays | `src/server/note_store.cpp:366-424` `copyOut`; `src/server/drivers.cpp:3732-3809` |
| Take: `Took <id> off the board[ (n file(s) copied into <work>)].`; the poster of a directed note may take it; a take whose copy would overwrite is refused and the note stays | `src/sync/notes.cpp:531-540` `takeNote`; `src/server/drivers.cpp:3738-3809` |
| The race: of any number of takers exactly one wins and gets the files; the others are told who and when and keep no copy | `src/server/drivers.cpp:3738-3776` (decided after the copy, losers' copies unlinked); `models/Notes.tla` `OneTaker`; `tests/server/notes_test.cpp:1600-1663` |
| The tool's own argument rules (id needed / not taken, id form, text only for post, to and attach only for post, name only for save, no taking/on/off) | `drivers/claude/src/bus-sender.ts:24-34` `notesArgs` |
| tools/list: `nexus_bus_status` offers the six board actions and `id`, `text`, `to`, `attach` (at most 20), `name` | `drivers/rpc/nexus_rpc/tools.json:209-289` |

v1's own tests of the same: `tests/server/notes_test.cpp` `board` (191-228), `boardListing` (230-246), `theBoard`
(1600-1663), `boardAttachScope`, `boardAttachOwnTempOnly`, `boardCopiesOffTheLoop`.

## Not in these cases, on purpose

- Attaching from the AI's own temporary directory: v1's is the wall's `nexus-ai-<dir>-<hash>` under the server's
  TMPDIR (`policy::aiTemp`); v2's wall names it differently, and a fixture cannot name it without choosing v2's design.
- More than 20 paths in `attach`: the tool's schema (`maxItems` 20, checked here) stops it before nexus.
- Persistence across a server restart, the 30-day keep of taken notes, `ais.json` `limit_keeps_out` and another AI's
  instance directory: these need a server restart or a clock or a roster shape the MCP surface does not give.
- That posting wakes no one: not visible through the MCP surface.
