# v1 parity fixture: /merge (card merge)

v1's behaviour for `/merge` and `/close all` as data, from release v1.0.80 (`6f6b54693`), for the v2 acceptance test
in `tests/behaviour/v1-parity/merge/`. Every expected value is v1's: copied from v1's own unit-test assertions or
composed from v1's source text, and each case lists the lines it comes from (`source`, as `<revision>:<path>:<lines>`):
`01058c7a` (v1.0.73) where the case was first written and v1.0.80 says the same, `6f6b54693` (v1.0.80) where its
answer changed. Example data only: invented AI names (`ada`, `bea`, `rowan` as a label), ids and times
(`time_zero_ms` 1796762460000 is 2026-12-08 20:41:00Z, `tests/sync/merge_test.cpp:39`).

- `cases.json`: 74 cases (format 29, choice 18, run 7, hub 9, mcp 11).
- `gen_cases.py`: writes `cases.json` (`python3 -I gen_cases.py > cases.json`); v1's words are spelled out in it, each
  beside the lines they mirror.
- `verify_v1_pure.cpp`: runs the format, choice and run cases through v1's own `src/sync/merge.cpp` and says any that
  differ (below).

## What the feature is, in v1

The person types `/merge` in any tab of an AI (`policy/rules/server/conversation.star:161-166` turns it into the op
`merge`; `/close all` into `close_all`, `:152-153`). The server (`src/sync/hub_merge.cpp`, `Hub::startMerge` `:249-338`):

- **Never asks, never refuses a busy tab.** A refusal is a notice in the tab it was typed in, and nothing changes
  (`:254-259`): the primary conversation (`:260-262`), a merge already under way (`:263-265`), a harness with no
  ranking or a model or effort it cannot rank (`:299`, words from `merge.cpp:284-363`), no room for the new session
  (`:304-307`). `/merge` with words after it: "Use /merge on its own: ..." (`conversation.star:164-165`).
- **Only this AI's sessions** (`:266-268`).
- **The result is named "merged"** (`:311-312`, `merge.h:158-160`) until the AI names it with `nexus_bus_status`
  action `name` (`hub.cpp:967-978`): lowercased (`merge.cpp:463-468`), its first line with anything on it, trimmed,
  cut at 48 characters with "…" (`tab_sessions.cpp:65-84`); "clear" in any case and empty are refused ("Give the name
  as some words."). `/close all`'s fresh session has no name ("new session" in lists, `hub.cpp:1002`).
- **Busy sources are stopped first, then archived, never waited for** (`hub_merge.cpp:340-358` `mergeBusy`;
  `:616-636`; `docs/merge.md:15-42`): a session with a turn open or due, a continuation, child agents, background
  work, queued prompts. The stop is the blank slate's per-session stop (its queue dropped), then the archive ends its
  driver and everything it ran. Only that session is stopped; idle ones are archived as they are.
- **What is kept**: every source is archived, never deleted (Command-L loads it back); the new session opens with a
  permanent bubble "Merging ada.1, ada.2." (`merge.cpp:470-474`) or, for /close all, "Closed all: ...", and runs at the
  highest model and highest effort among the sources, each on its own (`merge.cpp:279-429`; /close all keeps the typed
  tab's, `hub_merge.cpp:288-296`). One summary pass runs over one interleaved transcript (`merge.cpp:30-192`, prompt
  `:509-529`) in a session named "merge summary" that is archived after; the AI is then sent the opening, exactly
  `merge.cpp:531-539`. A failure gives every archived session back and says so in the new session
  (`hub_merge.cpp:903-1003`). The state machine is `merge::Run` (`merge.cpp:543-618`, `models/Merge.tla`).

## Case kinds

Each case has `id`, `kind`, `source`, and then `input` and `expect`, or `steps`, or `request` and `expect`. An
expectation names only what is checked: a key it leaves out is not compared.

### format (pure; adapter `pure("format", input)`)

`input.fn` is the v1 function (`merge.h`), the output object as follows:

| fn | input | output |
|---|---|---|
| label | ai, id | text |
| labelled | ai, text | id (0: none) |
| bubble | labels, close_all | text |
| bubble_labels | text | labels ([] for no bubble), close_all |
| opening | ai, made, labels, summary | text |
| lowered | text | text |
| render | line {label, ms, kind, text, queued} | text |
| interleave | streams [{label, entries [{kind, text, closed (default true)}], ms, queued}] | lines [{label, ms, text, queued}] |
| within | lines, budget | text, left |
| summary_prompt | ai, labels, transcript, left | text |

Kinds of entry: `person`, `ai`, `tool`, `bus` (another AI's message, rendered "message"), `notice` (rendered "nexus").

### choice (pure; adapter `pure("choice", input)`)

`input`: harness, ranking (`{models, efforts, variants}` as `merge.ranking` in `policy/rules/config.json:82-89`, or
null for none), settings `[{label, model, effort}]` (empty or "default" = the harness's default), catalog (optional:
`default`, `order`, `resolved`, `efforts`). Output: `ok`, `model`, `effort` (empty: left at the harness's default),
`why` (the refusal's words, shown to the person), `note` (why a setting stayed default; v1 logs it).

### run (adapter `run(input, steps)`)

`input`: `sources` (ids), `fresh` (true: /close all). Steps, in order: `tick` with `busy` (the ids still at work),
`summarized` with `ok`, `fail`, `restarted`, `make_fresh` (/clear in the new session), `gone` with `id` (archived by
someone else), `loaded_back` with `id`. After each step the adapter gives `archive`, `load`, `summarize`, `open`,
`failed` (that step's effects; none for steps that have none) and `phase` (waiting, compacting, done, failed),
`passes`, `archived`, `back` (sorted ids), `fresh`.

### hub (adapter `world()`, then `World::step` per step)

A world holds AIs `ada` and `bea` on harness `claude` with v1's shipped ranking, no catalog (the harness's default
model and effort unknown). Steps name sessions by alias (`"session": "one"`); `{one}` inside a string is that
session's id. The test binds and resolves aliases, and drives `mcp` steps itself. Ops, and what each observes:

| op | does | observes |
|---|---|---|
| open | a new session of `ai` (`harness`, if given, in place of claude) | id |
| open_primary | the primary conversation's session | id |
| set | the session's model and effort | |
| prompt | the person sends `text` in the session (a command such as `/merge` included) | accepted (false: refused) |
| answer | the AI answers `text` (empty: no text) and its turn ends | |
| busy | the session is at work: a `child` agent with that label, `background` work | |
| queue | the person queues `text` behind the running turn | |
| down | the session's driver goes down | |
| serve | one pass of the server (v1 `Hub::serveMerges`) | |
| bind_new | the newest session of `ai` (what /merge or /close all made) | id |
| bind_summary | the session of `ai`'s running summary pass | id |
| observe | reads a session | open, archived, name, model, effort, queue, turn_running, driver_ended, entries [{kind, text, compaction}] |
| stopped | every session stopped at its harness since the world began | ids (sorted) |
| phase | `ai`'s latest merge (v1 `Hub::mergePhase`) | phase: none, waiting, compacting, done, failed |
| last_send | the last prompt the server sent to an AI | session, text |
| ledger | the AI's ledger of work in flight as the session reads it | owned |
| sends_count, session_count | how many prompts sent to AIs, how many sessions open | count |
| mcp | `tool` called with `arguments` by the AI in `session`, over v2's MCP server | (reply) |

Expectations on an observe may also use `first` and `last` (an entry: kind, compaction and text keys),
`entries_count`, `no_kind` (no entry of that kind), `lacks_text` (no entry contains any). Text keys anywhere: `text`
(exact), `starts_with`, `contains`, `lacks`, `in_order`. `same_as` (with sends_count or session_count) compares with
the count bound by `as` earlier.

### mcp (v2's MCP server, McpServer::handle_json)

`request`: `tools/list`, or `tools/call` with `name` and `arguments`. `expect`: `is_error` and text keys on the reply's
first content text (a JSON-RPC error counts as is_error with its message); `session_name`, the session's name after.
For tools/list: the tool, the action values its schema must offer, its properties, and words its description must
hold (v1's `tools.json:210`). An argument refused before it reaches the server is v1's `STATUS_REFUSAL`
(v1.0.80 `bus_tool.py:77-78,86-91`, isError true, `driver.py:1166-1173`; v1.0.80 added `restart` to its list of actions); the server's own answers are not errors.

## Checking the fixture against v1

From a checkout of the base (v1's `src/` and v2's `app/broker/json.cpp` side by side), one compile and run:

```
c++ -std=c++20 -O1 -I. -Isrc tests/fixtures/v1-parity/merge/verify_v1_pure.cpp src/sync/merge.cpp \
    src/sync/bus_envelope.cpp app/broker/json.cpp -o /tmp/verify_v1_pure && \
  /tmp/verify_v1_pure tests/fixtures/v1-parity/merge/cases.json
```

At v1.0.80 (2026-12-22, hulk): `v1 pure cases: 54 checked, 0 mismatched`.

The hub and mcp cases are not run against v1 here (that needs v1's whole hub); their values are v1's unit-test
assertions (`tests/sync/merge_test.cpp`) and source words, cited per case.
