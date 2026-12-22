# v1 parity fixture: /stop and stay-stopped (card `stop`)

What v1 (release v1.0.80, `6f6b54693`) does when the person stops an AI, as data: inputs and the exact outputs, each
row citing the v1 source lines and tests it comes from. Written from main's source and tests alone, independent of
the port (`rowan/v2w-p-stop`). Names (`ada`, `bo`), ids and times are synthetic.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

The v2 acceptance test that reads it: `tests/behaviour/v1-parity/stop/stop_parity_test.cpp`.

## The feature in v1

- Every stop of the person's (Command-Escape, `/stop`, `/stop all`, the AI's last tab closed, `nexus-server
  stop-turn`) is the blank slate of the AI (`src/sync/hub.cpp:579-591`, `Hub::blankSlate`): its turns end, its
  queued prompts and given-back steers are dropped, its own wakes and timers are cancelled, its declarations dropped,
  its sub-agents stopped; the conversation's context is kept (`src/sync/stop_rule.h:18-22`).
- The AI is then *stopped* (`Hub::stopped`, durable as the store key `nexus:stopped:<ai>`, `src/sync/hub.cpp:5884`)
  until the person's own prompt to it (`src/sync/hub.cpp:600-605 (and 561-562 for the empty Enter)`). Nothing else ends it: not another AI, not a
  wake, not a restart (`docs/coming-back.md:121-160`).
- While stopped nothing but the person opens a turn (`sync::opensByItself`, `src/sync/stop_rule.h:35-36`): other
  AIs' messages and wakes for it are held, never lost, their senders told why (`Hub::holdReason`,
  `src/sync/hub.cpp:2082-2092`), and given after the person's prompt, which goes first.
- The pip is grey unless something actually runs (a turn, a sub-agent, a background program, a file job); what is
  only pending never shows blue while stopped (`sync::pendingShowsWork`, `src/sync/stop_rule.h:38-40`;
  `src/sync/hub.cpp:5679-5705`). `nexus_bus_status who` reads the AI as `stopped`, a state of its own
  (`src/sync/hub.cpp:1416-1424`), and `who <name>` gives each tab's `pip grey|blue|red since <time>: <why>`
  (`src/sync/hub.cpp:1152-1171`).

## Files

- `cases.tsv`: the text outputs. Columns: `id`, `driven` (`yes`: the v2 test checks it; `no`: v1 behaviour with
  no v2 surface to drive yet, kept for the port), `surface` (v1's tool or path), `caller`, `input` (the action and
  the state it is taken in), `match`, `expected`, `source` (v1 file:lines and the v1 test that asserts it).
- `behaviour.tsv`: observable effects with no text of their own (a turn opens or not, what reaches the driver, in
  what order). Columns: `id`, `driven`, `input`, `expected`, `source`.

`match` is one of:

- `line`: some line of the output is exactly `expected` (placeholders aside);
- `contains`: `expected` occurs in the output (it may span lines);
- `absent`: `expected` does not occur in the output.

In `expected`, `\t` and `\n` are a tab and a newline. Placeholders stand for what v1 fills in from the clock or the
run, as `src/sync/bus_peer.h:86-101` (`busSentLine`) and `src/sync/hub.cpp:2000-2010` (`sentOf`, `timeOf`) format it:

| placeholder | v1 text |
|---|---|
| `{UTC}` | `2026-12-01T16:00:07Z` (`%Y-%m-%dT%H:%M:%SZ`) |
| `{SENT}` | the held message's `Sent:` time as `{UTC}`, or `it was sent` when its prompt has none (`hub.cpp:2311`) |
| `{AT}` | `at {UTC}`, or `at a time not known (before the server last started)` (`timeOf`) |
| `{ANY}` | any text without a tab or newline (a tab's title, model, effort) |
| `{N}` | a decimal number |
| `{SINCE}` | ` since {UTC}`, or nothing when the colour's start is not known (`hub.cpp:1157-1158`) |
| `{FOR}` | `\tfor <n>s`, or nothing (`hub.cpp:1117`) |
| `{STATE}` | `idle` or `working` (`hub.cpp:1346`) |

## Cases and where each comes from

Text (`cases.tsv`), 18 rows, 15 driven:

| id | v1 source |
|---|---|
| who-stopped-head | `hub.cpp:1118-1119` head line, `1416-1424` state `stopped` and `for` from the stop; `tests/store/durable_test.cpp:1129-1130` |
| who-stopped-for | same; `durable_test.cpp:1131-1133` (7 s later) |
| who-named-stopped | `hub.cpp:1131-1133`; `durable_test.cpp:1133-1134` |
| who-named-no-person-line | `durable_test.cpp:1135` |
| who-pip-grey-stopped | `hub.cpp:1152-1171` session line, `5697` pending never shows while stopped, `5701-5702` why |
| who-pip-blue-live-work | `hub.cpp:5686`; `tests/server/notes_test.cpp:2894-2924` |
| who-stopped-head-live-work | `hub.cpp:1320` (pips count what runs), `1416-1424` |
| who-offline-stopped-suffix (not driven) | `hub.cpp:1118-1125` |
| who-after-prompt | `hub.cpp:600-605 (and 561-562 for the empty Enter)`; `durable_test.cpp:1137-1139` |
| who-after-prompt-head | `hub.cpp:1118-1119,1346`; `durable_test.cpp:1139` |
| send-receipt-held | `src/server/drivers.cpp:3254-3256` (receipt = id + `busDelivery`), `hub.cpp:2082-2092,2303-2312`; `notes_test.cpp:2853-2855` |
| send-receipt-id | `notes_test.cpp:2854` |
| delivery-held | `hub.cpp:1241-1244` (`delivery <id>`), `2303-2312` |
| delivery-given-while-stopped | `hub.cpp:2314-2318`; `stop_rule.h:28-33` (`keptByStop`) |
| delivery-unknown-id | `hub.cpp:1241-1244` |
| bus-inbox-refused-stopped (not driven) | `hub.cpp:1796-1799` (a message-bus message from outside nexus stays in the inbox) |
| send-from-stopping-turn | `src/server/drivers.cpp:2715-2721`; `notes_test.cpp:2624-2657` |
| goal-reminder-passed-over (not driven) | `hub.cpp:2946-2952` (a server log line, no MCP surface) |

Behaviour (`behaviour.tsv`), 16 rows, 12 driven: the stop ends the open turn, clears the person's queue, cancels the
AI's own wakes and timers, drops its declarations (not driven: v2's ledger is not wired to the stop), sets the
stopped state; peers' mail and wakes are held and nothing opens a turn while stopped; the stop survives a restart;
the person's prompt ends it and goes first; what was held is then given and never lost; live work stays blue until it
ends, then grey. Not driven (no v2 entry for the person's act yet): the empty Enter that ends a stop and sends
nothing (`notes_test.cpp:2579-2622`), closing one tab of several (`notes_test.cpp:2926-2966`), `/stop all`
(`hub.cpp:586-591`, `src/sync/client.h:127-135`).

v1 PRs: #1223 (blank slate), #1272 (stay stopped), #1293, #1295 (every stop is the blank slate; one rule for pip and
waking, re-d8dd5c9e), #1301 (harness timers), #1315 (pip truth), #1340 (stopped in who), #1919 (who <name> gives
each tab's pip and why). Models: `models/StopGrey.tla` (`NoTurnWhileStopped`, `StoppedGreyIffNotLive`, `MailKept`,
`HeldMailGiven`, `BlankSlateEmpty`), `models/TurnStop.tla` (`StopClearsQueue`).
