# v1 parity, PORTS row 24: an overdue timed message says how late it is and when it was set

Row 24 of the PORTS list (v1.0.66, PR #1316, merge 95cf7d0ab, change e0d6d181b; baseline "App. 65–73: MISSING").
v2 home: `app/bus/scheduler.cpp` / `app/bus/bus.cpp` (`BusEngine::tick` builds the wake's prompt with
`format_wake_prompt`, `app/bus/codec.cpp`). Driven by `tests/behaviour/v1-parity/row-24/`.

All text below is v1's at release v1.0.80 (`6f6b54693`), the same as at main 01058c7a, where the lines are
cited; data is synthetic (AI `ada`, invented subjects, times from
2026-12-01T18:00:00Z).

## v1 rules the cases come from (main 01058c7a, the same at v1.0.80)

- `src/sync/notes.h:142-147`: a one-shot wake is overdue when delivered at least `kOverdueMs` = 60 000 ms after its
  due time; a timer (`every` > 0) never is. `src/sync/notes.cpp:403` `overdue()`.
- `src/sync/notes.cpp:426-431` `overdueLine`: `OVERDUE: due <due> (<late> ago; set <posted>)`, `<late>` is
  `durationText(now - due)` (`notes.cpp:180`, units d h m s, zero units skipped) with a trailing seconds part cut when
  any of d/h/m is present ("Minutes are enough"). Times are `utcTime` (`notes.cpp:119`), `YYYY-MM-DDTHH:MM:SSZ`.
- `src/sync/notes.cpp:433-441` `overdueHead`: one message has its own head ("A timed message came due while you were
  away or busy. ..."); two or more say "<n> timed messages came due while you were away or busy. ...".
- `src/sync/notes.cpp:444-447` `overdueIndex`: `[i of n] ` before each line of a batch, nothing before one alone.
- `src/sync/notes.cpp:450-455` `overduePrompt`: head, then per wake `\n\n` + index + line + `\n` + `wakePrompt(w)`;
  `wakePrompt` (`notes.cpp:392-401`) is `Note from <author>, set for <due> (posted <posted>; id <id>)` then the bus
  envelope (`src/sync/bus_envelope.cpp:55-84`; its `--- <mark> ---` line is random, so fixtures stop before it).
- `src/sync/notes.cpp:457-463` `overdueDisplay`: the transcript text, head + per wake
  `\n\n` + index + line + `, from <author> (id <id>)\n\n<subject>\n\n<body>`.
- `src/server/drivers.cpp:3544-3557` `deliverOne`: a lone wake that is overdue now goes out with
  `overduePrompt({w})` / `overdueDisplay({w})`; one not overdue keeps the plain `wakePrompt` / "Note, set for ...".
- v1's own tests: `tests/server/notes_test.cpp:343-377` (`overdueParts`, incl. "One overdue alone ... no [1 of 1]")
  and `:2054-2091` (`overdueWakesComeTogether`, "Busy for hours").

## Files per case

- `wake-N.env`: one scheduled wake as `nexus_bus_send` takes it (`from`, `to`, `in`, `every`, `key`, `subject`,
  `body`); `posted` is when it was scheduled (always 2026-12-01T18:00:00Z).
- `now`: when it is delivered (the server ticks first at this time).
- `prompt.prefix`: exact start of the one prompt, up to the envelope's random mark. `prompt.contains` /
  `prompt.absent`: one needle per line that must / must not appear in the timed prompts.
- `v1-display.txt`: v1's transcript text (`overdueDisplay`), for reference; v2's bus has no separate display field.
- `v1-prompt.prefix` (case 08): v1's batch prompt start, for reference; batching is not this row.
- Escapes in all text files: `\n` is a line break, `\\` a backslash; each file ends with one newline not part of it.
- `{idN}` is the id the server gave wake N.

## Cases (8)

| case | input | v1 says |
|---|---|---|
| 01-lone-2h40m-late | note in 10m, delivered 2h40m after due | one-message head, `OVERDUE: due 18:10:00Z (2h40m ago; set 18:00:00Z)`, then `Note from ada ...`; no `[1 of 1]`, no count |
| 02-lone-seconds-dropped-1h30m45s | 1h30m45s late | `(1h30m ago; set ...)` |
| 03-lone-hours-and-seconds-2h0m5s | 2h0m5s late | `(2h ago; set ...)` (zero minutes skipped, seconds cut) |
| 04-lone-whole-days-2d | exactly 2d late | `(2d ago; set ...)` |
| 05-lone-threshold-exactly-1m | exactly 60 s late | overdue, `(1m ago; set ...)` |
| 06-not-overdue-59s | 59 s late | not overdue: plain `Note from ada, set for ...`, no OVERDUE |
| 07-timer-never-overdue | every 10m (key ci-watch), 45m late | never OVERDUE |
| 08-two-overdue-each-says-set | two notes, 4h50m and 4h40m late | each line `OVERDUE: due <t> (<late> ago; set <t>)`; never the pre-#1316 `(<late> ago)` |
