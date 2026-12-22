# v1 parity fixture: PORTS row 9 — a turn the driver's own code fails is said as its exception

Row (PORTS-sync.md, row 9): v1.0.72, main PR #2052, baseline "App. 65–73: UNVERIFIED". A turn the driver's own code
fails is reported as its exception (type, message, file:line), not as "harness failed to start"; the driver goes on to
its next turn. v2 home: `app/drivers/sessions.cpp` (turn error path).

Source: release v1.0.80 (`6f6b54693`); lines at main `01058c7a` (v1.0.73), the same at v1.0.80. PR #2052 is commit `66ff0ab79` ("driver: a turn the driver's own code fails is said
as its exception"). All data here is synthetic; nothing secret, nothing remote.

Files:
- `cases.json` — the cases, inputs to exact v1 outputs.
- `gen_v1_fixture.py` — recomputes every `v1_said` from v1's own `driver_failure()` (extracted from release v1.0.80
  and run offline on synthetic exceptions): `python3 -I tests/fixtures/v1-parity/row-09/gen_v1_fixture.py`.
  Line numbers in `v1_said` (`driver.py:3`) are the synthetic raiser's, not driver.py's; the shape is what matters.
  Run at v1.0.80 on 2026-12-22 (hulk): every `v1_said` in `cases.json` is what it printed.

## Where each case comes from (paths at 01058c7a, the same at v1.0.80)

| cases.json | v1 source |
|---|---|
| `said_format`, `said_rules` prefix, type, message, empty message | `drivers/rpc/nexus_rpc/driver.py:1783-1795` (`driver_failure`) |
| `message_whitespace`, `message_cap` (299 + U+2026) | `driver.py:1792-1793` |
| `where`: innermost frame in the driver's package, file name only; none: no suffix | `driver.py:1786-1791` |
| `code` harness; same sentence on stderr | `driver.py:1700-1708` (`except Exception` in `Turn.run`) |
| `turn_cases` type-error, key-error, runtime-error; two failing turns in a row, serve exits 0 | `drivers/rpc/test_driver.py:3838-3883` (`DriverFailureSaid.test_a_driver_bug_is_said_as_its_exception_and_the_driver_goes_on`) |
| runtime-error `before_2052` (escaped serve) | PR #2052 message; `66ff0ab79^:drivers/rpc/nexus_rpc/driver.py` `except (TimeoutError, OSError, ValueError, TypeError, KeyError, AttributeError)` |
| `harness_cases` harness-late, harness-not-started: old sentence kept | `driver.py:1690-1698`; `test_driver.py:3885-3891` |
| `harness_cases` not-json-line | `driver.py:271-274` (`Rpc.read`); `test_driver.py:2855-2860` |
| `message_ids` | `src/server/driver_messages.cpp:80-85` (rule order: first match wins, ASCII case ignored); `tests/server/driver_messages_test.cpp:164-169` |
| `sequence.who_after_error_while_idle` | `src/server/supervisor.cpp:972-997` (`downWhy`: "its last turn ended in an error: " + said, trailing `.`/space trimmed); `supervisor.cpp:700-750` (Down while idle after an errored turn, until a turn works); `src/server/driver_messages.h:47-55` (Broken: red cursor, cause logged, no transcript item) |
| `sequence.row_done_check` (a further turn succeeds) | PORTS row 9 done check |

## Notes for the port

- v1's rule order means a driver failure whose message contains a word of an earlier rule (e.g. "rpc", "effort",
  "sandbox") is classed by that rule, not `turn_failed`; v1 avoids paths in the sentence (file name only) partly for
  this. Any v2 message-id table should keep the same order.
- `v1_only_cases` depend on Python tracebacks (frame walk). C++ exceptions carry no frames, so the v2 test does not drive
  them; v2 must still name a place (`(at <file>:<line>)`, file name only), as the row's card says — from the catch
  site or a `std::source_location` captured at the throw.
- The harness-late / not-started sentence is kept by v1 for `TimeoutError`/`OSError`. v2 reports a harness that does not
  start as a `Status` from `start_driver`, not as a turn error, so the behaviour test drives only the not-JSON line of
  `harness_cases`.
