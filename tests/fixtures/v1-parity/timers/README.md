# v1 parity fixture: timers (timed messages)

v1's behaviour at `main` 01058c7a, written as data: `cases.json`. The behaviour test that runs it against v2 is
`tests/behaviour/v1-parity/timers/` (`v1_parity_timers`).

Feature: `nexus_bus_send` with `at`, `in`, or `every` with `key`; a key again replaces; at most 30 days ahead; a
timer's missed times come as one; `nexus_bus_status` `scheduled` and `cancel`; the turn a due one arrives as
("Note from ...", "Timer from <ai>, due ..., repeating every ...", and OVERDUE for a late note).

## Shape

Ten scenarios, each run in a fresh world: AIs `ada` and `bo` (`zed` is not one), a fake clock starting at
2026-12-01T16:00:00Z, nothing read from the wall. 102 steps check something (167 checks when run, the 49-send
repeat and the schema's properties counted one by one). Step kinds, placeholders (`{wN}` a wake id, `{MARK}` an
envelope's random mark, `{i}` a repeat's index) and the clock are described in `cases.json` itself.

The texts are what the AI sees through MCP. Where v1's Claude driver answers before the server does
(`drivers/claude/src/bus-sender.ts:131-144`), the driver's words are the fixture's: "Give at or in, not both."
(the server's own, never reached through MCP, is "Give \`at\` or \`in\`, not both.").

## Where each case comes from (paths at 01058c7a)

| Scenario | What it pins | v1 source |
|---|---|---|
| schema | `at`, `in`, `every`, `key` patterns; `scheduled`, `cancel` and the `id` pattern on `nexus_bus_status`; the description's promises | `drivers/rpc/nexus_rpc/tools.json:130` and the `nexus_bus_status` entry |
| one-shot-self | `in`: receipt, listing, not a second early, delivered once at its time, then gone | `src/server/drivers.cpp:3459` (receipt), `src/sync/notes.cpp:197` (wakeTime), `:392` (wakePrompt), `:465` (scheduledText), `src/sync/bus_envelope.cpp:55` (envelope), `tests/server/notes_test.cpp:994-1006` |
| at-to-other-ai | `at` in its space form without seconds, `nexus/<ai>`, "to bo" / "from ada" | `src/sync/notes.cpp:138` (parseUtc), `src/server/drivers.cpp:3415-3428` (withoutNexusPrefix, the checks) |
| refusals | every refusal word for word, and nothing kept | `bus-sender.ts:137-142`; `drivers.cpp:3426-3433`; `notes.cpp:203-216` (wakeTime), `:220-243` (wakeSchedule), `:265-266` (4000 characters) |
| boundaries | in 30d, every 5m and 30d accepted; `every 90m` said as 1h30m; listing sorted by due, ties in set order; a subject cut to 97 characters and "..." | `notes.h:33-38`, `notes.cpp:180` (durationText), `:48` (firstLine), `:465-482` |
| timer-cadence-coalesce | each slot a "Timer from" turn; never into a turn; the slots missed while busy come as one, the earliest missed due named, the next on the cadence after now; a late timer is never OVERDUE; cancel stops it for good | `notes.cpp:245` (nextDue), `:312` (wakeDelivered), `:392-400`, `:403` (overdue: a timer never is), `drivers.cpp:3454`, `tests/server/notes_test.cpp:2095-2180` |
| replace-by-key | timer replaces timer, note replaces note, a note and a timer of one key replace each other; the replaced never arrive | `notes.cpp:275-293`, `drivers.cpp:3454-3462`, `tests/server/notes_test.cpp:417-440` |
| cancel-and-other-ai | a timer to another AI; author or recipient may cancel, nobody else; an unknown id | `notes.cpp:368` (cancelWake), `drivers.cpp:3659-3666` |
| one-shot-overdue | a note due during a turn waits for its end and comes marked OVERDUE (1 minute late or more); two come together, earliest first, "[1 of 2]" | `notes.cpp:403-462` (overdue, overdueLine, overdueHead, overdueIndex, overduePrompt), `drivers.cpp:3544-3611` |
| pending-limit | 50 pending per author; a key already held still replaces at the limit; the limit is per author | `notes.h:35`, `notes.cpp:280-286` |

## Not covered, on purpose

- A key per session for a note to yourself (`notes.cpp:275-279`, "set in another session" in `scheduled`): it needs
  two sessions of one AI, which is roster/session work (Stella's), not this card's.
- The note nexus sends an author when its recipient is removed (`notes.cpp:330`, `dropWakeGone`): AI removal is roster.
- The store's version 1/2 format and restart recovery (`notes.cpp:66-71`): storage, not the MCP surface.
- `who`'s "waiting until" for a note to yourself (`notes.cpp:385`, waitingUntil): presence, its own card.

## Which v1 this file is

The header stays `v1_commit` `01058c7a` (1.0.73). The pending-limit refusal is v1.0.80's:
`src/sync/notes.cpp` and `notes.h` did not change between those two. `src/sync/hub.cpp` changed
by 123 lines, so the other answers are unconfirmed for v1.0.80 until this suite has a generator.
That confirmation is row 0.10's. `overrides.json` accepts the 51st pending message (row 3.9)
and names that one step's expect; it does not copy the rest of the scenario.
