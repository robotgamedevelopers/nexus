# v1 parity fixture: session naming and show sessions

v1's behaviour for two `nexus_bus_status` actions, written as data. Everything comes from release v1.0.80 (`6f6b54693`).

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

- `name`: an AI names the session it is in. The name is kept lowercase, and its AI's session menu shows it.
- `show sessions`: every open tab of every nexus AI, one line each: ID, AI, tab name, address, model and effort. There are 32 lines to a page. An optional `name` keeps one AI's tabs, and `after` gives the next page.

All data is invented: the AI names (`ada`, `bea`, `cy`, `dee`, `ghost`, `zed`), the session ids, the names, and the
model catalog.

`cases.json` holds 34 cases with 43 calls, plus one surface check. It is read by
`tests/behaviour/v1-parity/session-name/session_name_parity_test.cpp`.

## Format

- `surface` describes what `tools/list` must say of `nexus_bus_status`:
  - its action enum includes `name` and `show sessions`
  - its properties include `action`, `name`, `text` and `after`
  - `after`'s pattern is `^[0-9]{1,20}$` and its description is `Last session ID seen with show sessions.`
  - the tool description contains v1's two sentences for these actions

  Source: `drivers/rpc/nexus_rpc/tools.json:210` (description), `:235` (enum), `:280-287` (`after`).
- Each case has these fields:
  - `seed`: the live sessions the server holds (see `v2_session_seam.h` for the field meanings)
  - `caller`: the AI and the session id the calls come from
  - `steps`: calls made in order, against the same server state. Each step has the tool `args`, and the exact `is_error`
    and `text` of the answer.
- An answer the nexus server gives has `is_error: false`, even a refusal such as `No such Nexus AI.`. The server
  answers in `bus-result`'s result (`src/server/drivers.cpp:2653,2686`), and the driver shows it with
  `isError: Boolean(error)` (`drivers/claude/src/bus-sender.ts:87-88`). A refusal by the driver's own argument check
  has `is_error: true`.

## Rules, and where each comes from (paths at `01058c7a`, the same at v1.0.80)

| Rule | Source |
|---|---|
| `show sessions` becomes the line `show sessions <name or *> <after or 0>`. Any key other than action, name and after, a name failing `^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$`, or an after failing `^[0-9]{1,20}$` is refused with `List tabs with an optional AI name and last session ID.` | `drivers/claude/src/bus-sender.ts:18,39-44` |
| `after` on any other action is refused with `Only show sessions takes after.` | `bus-sender.ts:45` |
| `name` takes exactly `text`. The text must not be blank and must be at most 1024 UTF-16 units. Anything else is refused with `Give the name action the session's name as text (some words), and nothing else.` | `bus-sender.ts:46-51` |
| The kept name is `lowered(shortName(text))`. The answer is `This session is named "<name>": its AI's session menu shows it.` An empty result, or `clear` in any case, answers `Give the name as some words.` and keeps nothing. An unchanged name is not committed again but gets the same answer. Only the caller's own session changes. | `src/sync/hub.cpp:967-979`; `tests/sync/merge_test.cpp:457-458` |
| `shortName`: the first line that has anything on it, with spaces, tabs and CRs trimmed from both ends. It keeps at most 48 characters, cutting between UTF-8 sequences, and adds `…` when it cuts. Inner tabs are kept. | `src/sync/tab_sessions.cpp:65-84`; `tab_sessions.h:77-83` (`kSessionLabelChars` 48) |
| `lowered` lowercases ASCII letters only; every other character stays as it is (`ÉCOLE` gives `École`). | `src/sync/merge.cpp:463-468`; `merge.h:163-164` |
| An unknown AI answers `No such Nexus AI.`. That includes an owner of sessions that is not in the accounts registry. | `hub.cpp:987` |
| Rows are the live sessions with id > after that are owned by a nexus AI (only the named one, if a name is given), in ascending id order. A session owned by a non-AI is never listed. | `hub.cpp:988-993` |
| The header is `ID\tAI\tTab name\tAddress\tModel\tEffort`. Each row is `<id>\t<ai>\t<tab name>\tnexus-<ai>-<id>\t<model>\t<effort>`, joined by `\n`, with no trailing newline. With no rows, the answer is the header alone. | `hub.cpp:996-1010`; `tests/sync/merge_test.cpp:1168-1191` |
| Paging: at the 33rd row the answer stops and adds `\nMore sessions: repeat with after=<id of the 32nd row>`. Exactly 32 rows get no such line. | `hub.cpp:999-1000`; `tests/store/durable_test.cpp:914-915` |
| The tab name is the session's own `name`, else `harness_name`, else `prompt_name`, else `shortName` of its first person prompt that is not a slash command, else `new session`. Tabs, newlines and CRs in it are shown as spaces. | `hub.cpp:1002-1003`; `src/sync/tab_sessions.cpp:86-103` |
| Model and effort come from `settingWords(catalog, model, effort)`. An empty or `default` setting shows `default`, followed by what it runs as in brackets when the catalog says: `default (opus, claude-opus-5-5)` or `default (high)`. An alias shows its full id (`sonnet (claude-sonnet-5-5)`), with the variant its value carries (`fable (claude-fable-5-2[1m])`). A model the catalog does not name shows alone (`haiku`). With no catalog, both show `default`. | `src/sync/merge.cpp:271-276,431-461`; `merge.h:148-157`; `hub_merge.cpp:167-217`; `tests/sync/merge_test.cpp:1155-1191` |

## Cases

| Case | What it pins |
|---|---|
| show-all | every AI's tabs; all five tab-name sources; model and effort words; the non-AI `ghost` left out; inner tab shown as a space |
| show-one-ai, show-own-ai | `name` keeps one AI's tabs |
| show-after, show-after-with-name | `after` is exclusive, alone or with a name |
| show-after-past-end, show-ai-without-tabs | the header alone |
| show-unknown-ai, show-not-nexus-ai | `No such Nexus AI.` (not an error) |
| show-bad-name, show-bad-after, show-empty-after, show-long-after, show-extra-key | the driver's show-sessions refusal |
| after-on-other-action, after-on-name | `Only show sessions takes after.` |
| page-first, page-second, page-exactly-32, page-walk | 32 a page, the `More sessions` line, no line at exactly 32 |
| name-lowercase | lowercase; the menu (show sessions) shows it |
| name-first-line-trimmed | first non-blank line, trimmed |
| name-cut-48, name-exactly-48, name-cut-utf8 | the 48-character cut with `…`, counted in characters, not bytes |
| name-ascii-only-lowered | only ASCII letters lowered |
| name-inner-tab | a tab kept in the name, shown as a space by show sessions |
| name-clear-refused | `clear` is no name; the old one stays |
| name-renamed | a rename wins; a repeat gives the same answer; other sessions are untouched |
| name-blank, name-missing-text, name-extra-key, name-1025 | the driver's name refusal |
| name-1024 | the longest text accepted, cut to 48 |

## Not covered here

- The Python RPC driver (`drivers/rpc/nexus_rpc/bus_tool.py:96-118`) refuses invalid queries with its own long
  `STATUS_REFUSAL` text, not the Claude driver's words. These cases use the Claude driver's words, because the v2
  broker serves the tool itself, as the Claude driver's native tool does.
- JSON-schema rejections by the harness (for example `text` over 65536 characters, or `name` over 255) happen before
  nexus sees the call, so their wording is the harness's.
- A closed tab disappears from the list (`tests/sync/merge_test.cpp:1201-1207`). This needs a close action, so it is
  not part of this surface.
- The `merged` default name of a `/merge` session belongs to the merge card.
