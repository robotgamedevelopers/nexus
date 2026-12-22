# v1 parity fixture: bus-lease (at-most-once delivery across the delivery lease)

v1's behaviour (release v1.0.80, `6f6b54693`) for a message from one AI to another whose recipient's turn runs long, as data, for
the v2 behaviour test in `tests/behaviour/v1-parity/bus-lease/`. It is the contract v2's `state.md` H3 breaks: in v2 a
message the driver was given but has not confirmed is put back and given again once `BusOptions::pending_lease_ms`
(600000 ms, `app/bus/bus.h:24`) has passed (`BusEngine::requeue_expired_pending_locked`, `app/bus/bus.cpp:552-562`,
called from `dispatch_session` and `tick`, `app/bus/bus.cpp:1215` and `:1631`), and the first attempt's confirmation is then refused as
`unknown_attempt` (`app/bus/bus.cpp:1428-1434`). v1 has no lease: time alone never gives a message again.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

Synthetic data only: AIs `alpha` (sender) and `beta` (recipient), invented subjects and bodies, a fake clock.

## v1's rules, with the lines they come from (all at `01058c7a`, the same at v1.0.80)

1. A message written to the recipient's driver in a turn is delivered, and is never written again.
   `models/BusMail.tla:13-15` ("delivered  written to the driver in a turn ... Never written again"),
   `models/BusMail.tla:233-236` (`NoLoss`, `NoneTwice`). `src/sync/hub.cpp:2157-2170` (`Hub::busWritten`: marks it
   delivered once, and only when not delivered already). `src/sync/hub.cpp:1973-1975` (`mailDelivered`: delivered
   while its delivered count is past its put-back count).
2. Nothing in v1 gives a message again because time passed. The only re-give is a restart of nexus that cut the turn
   it was written in (`src/sync/hub.cpp:2181-2216` `cutTurnMail`, PR "A restart that cuts a turn gives its messages
   from other AIs again", `c85d6f09f`; `models/BusMail.tla` `Crash`, `NoneOnlyInACutTurn`), and that re-give carries
   nexus's warning (`src/sync/hub.cpp:2218-2222` `replayPrompt`). The restart cut is not a case here: it is not the
   lease, and v2 has no restart-cut surface to drive yet.
3. A message given to the driver and not yet written waits there for the next turn however long the current turn
   runs; its status says so (`src/sync/hub.cpp:2314`).
4. A failed start of the driver leaves the message waiting (not delivered) and it goes when the driver starts again;
   that later give is its first delivery, not a second (`src/sync/hub.cpp:2257-2267` `busWakeFailed`: skips a
   delivered message; `src/sync/hub.cpp:2322-2323`).

## Exact status text (`nexus_bus_status delivery <id>`, `Hub::busDelivery`, `src/sync/hub.cpp:2269-2327`)

Times are `timeOf` (`src/sync/hub.cpp:2007-2010`): `"at "` then `busSentLine` without `"Sent: "`
(`src/sync/bus_peer.h:86-99`), `%Y-%m-%dT%H:%M:%SZ` in UTC.

| state | text | line |
|---|---|---|
| delivered | `DELIVERED at <delivered>: <to> was given it in a turn.` | `hub.cpp:2302` |
| given, not yet written | `QUEUED at <given>: given to <to>'s driver, for its next turn.` | `hub.cpp:2314` |
| ... after a failed start | the line above, then ` WAKE FAILED at <failed>: <to>'s driver could not be started for it; nexus starts it again for what waits.` | `hub.cpp:2322-2323` |

## The timeline (`timeline.tsv`)

Tab-separated: `case`, `t_ms`, `action`, `arg`, `expect`. `t_ms` is milliseconds after T0 = 1796000000000
(2026-11-30T00:53:20Z), the fake clock's time for that step; the steps of a case run in order. The lease boundary is
probed at 599999, 600000 and 600001 ms, then well past it (1 h, 2 h).

| action | arg | expect |
|---|---|---|
| `send` | `<key>;<subject>;<body>`: alpha sends to beta | `ok` |
| `pump` | `-`: the server's pass (engine only) | `written=N`: beta's transcript holds the body in exactly N items |
| `dispatch` | `-`: the bus gives beta what waits (contract only) | `given=N`: N new deliveries the driver took (answered accepted or pending; refused starts do not count) |
| `sink` | `pending`, `accept` or `fail`: what beta's driver answers next (contract only) | `ok` |
| `confirm` | `<key>`: beta's driver says the turn it was given `<key>` in has it | `ok` |
| `status` | `<key>` | the exact v1 status text |
| `total` | `<key>` | how many times in all the driver took it: `1` is at-most-once |

## Cases (3 cases, 33 steps)

- `01-engine-turn-past-lease`: through the engine's RPC surface (`bus.send`, `bus.status`) with a live mock driver
  whose turn stays open for two hours. v1: written once, DELIVERED from the first second, never written again.
- `02-given-unconfirmed-past-lease`: the bus's driver contract (a driver that takes the message and confirms the turn
  later, `WakeDeliveryOutcome::DispatchedPendingConfirm`), the turn confirmed only at 1 h. v1: given once, QUEUED
  (given to the driver) until written, then DELIVERED at the confirmation; never given again. This is H3.
- `03-wake-failed-retried-past-lease`: the first start fails; the retry at 11 min (past the lease) is the first and
  only delivery. Guards against a fix that turns "never again" into "never retried".
