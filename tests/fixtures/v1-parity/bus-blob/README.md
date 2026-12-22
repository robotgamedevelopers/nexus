# v1 parity fixture: bounded bus storage (bus-blob)

v2 finding `fable-whole.md` H6 (docs/design/v2-review-status.md, row "Bus state is one blob that only grows", OPEN,
`app/bus/bus.cpp:121-138`): every message the A9 bus has ever carried stays in `BusState::messages`, body and prompt
included, after it is delivered (`app/bus/bus.cpp:1355-1360` sets `Delivered` and keeps the record). This fixture states
what v1 (main `01058c7a`) keeps, as volumes over time, so v2 can be held to it.

`cases.txt` is the fixture: 6 cases, 31 expectations. Its grammar is at its top; the behaviour test that runs it on v2
is `tests/behaviour/v1-parity/bus-blob/`. Data is synthetic: invented AI names, bodies of a repeated letter, a manual
clock.

## What v1 keeps (the retained set)

Every line cites main `01058c7a`.

1. **A message is kept by the bus only while it is in flight.** v1's bus working set for nexus mail is `Hub::held_`,
   "messages nexus holds for a recipient that cannot take them yet" (`src/sync/hub.h:1419-1425`). A held message is
   one transcript entry in the recipient's session plus a `nexus:held:<session>:<id>` receipt, written in one step
   (`src/sync/hub.cpp:1814-1826`); once given it leaves `held_` (`src/sync/hub.cpp:2120-2148`). Its body is written
   once, in the recipient's transcript, never into a bus record that is rewritten.
2. **A message given in a turn leaves a receipt, never its body.** The receipts are the store's applied keys
   `nexus:mail:<session>:<id>` and `nexus:delivered:<session>:<id>` (`src/sync/hub.cpp:1937-1943`,
   `src/sync/hub.cpp:1973-1980`). `delivery <id>` answers from them alone (`Hub::busDelivery`,
   `src/sync/hub.cpp:2269-2310`): `DELIVERED at <time>: <name> was given it in a turn.`, and for a held one
   `QUEUED since <sent>: nexus holds it. <reason>`. Cases M1, M2 check the first word(s) only; the rest of the wording
   is the delivery-status card's.
3. **A refused send writes nothing** (`Hub::sendBus` returns before any commit, `src/sync/hub.cpp:1658-1730`; for an
   unknown name: `zed is not an AI of this nexus and not in your message bus roster, so nothing would read it. Check
   the name with nexus_bus_status who; an AI outside nexus is reachable once it is enabled in the fleet's
   nova-config.`, `src/sync/hub.cpp:1722-1725`). Case M3.
4. **Wakes: a one-shot wake is removed when delivered; a timer is one record. At most 50 pending per author.**
   W1 is v1.0.80's record (`6f6b54693`): the 51st timed message is refused
   (`kMaxOpenPerAuthor = 50`, `src/sync/notes.cpp:283-284`). v2 has no such cap (row 3.9).
   That difference is `overrides.json`, applied by the test. `cases.txt` is not edited to match v2.
   This suite has no generator. `wakeDelivered` erases a one-shot wake and
   moves a timer's due (`src/sync/notes.cpp` at the tag, 312-321), called on delivery
   (`src/server/drivers.cpp:3525-3528`). A timer set again with its key replaces itself. Each delivery leaves one
   receipt key (`deliveryId`, `src/sync/notes.h:136-139`). Cases W1, W2. M1 and M2 are unchanged.
5. **Board: at most 50 open notes per author; a taken note's record is kept 30 days, then dropped.**
   `kMaxOpenPerAuthor` (`src/sync/notes.h:35`), refusal text at `src/sync/notes.cpp:510-512`, a taken note is not
   open (`tests/server/notes_test.cpp:222-227`); `kTakenKeptMs = 30 d` (`src/sync/notes.h:42-43`), dropped when
   `takenAt + kTakenKeptMs < now` (`src/sync/notes.cpp:542-544`), tested at `tests/server/notes_test.cpp:219-221`.
   Case B1. v2 has no open-notes cap (row 3.9; v1 main removed it too, 984a1acd4): `overrides.json` turns each
   refused post into an accepted one and raises the record counts to match.

## Size bound

v1 is not O(1) in history: a store session is never removed (`src/store/store.h:20-22`) and applied keys are never
pruned, so each message given leaves its receipt keys for good (about 80 bytes: key text, counter, framing). What v1
bounds is the rest: the bus's own records grow with what is in flight, not with what was ever carried, and no body is
kept by the bus after delivery. The fixture turns that into numbers, measured as the durable bus bytes (A9's store
records: meta plus every message, wake and board record) since `mark`:

| what | allowance | why |
|---|---|---|
| message given in a turn, wake or timer delivery | 256 bytes | a receipt (v1: ~80), never the body |
| message in flight | 2 x body + 1024 bytes | kept whole, as v1's transcript entry and held receipt |
| board note (open, or taken within 30 days) | 1024 bytes | short synthetic text |
| refused send | 0 | nothing written |

Bodies in the cases are 2048 bytes (messages) and 1024 bytes (wakes), so a store that keeps delivered bodies exceeds
the bound at every checkpoint: M1 at 100, 500 and 1000 messages over 100 minutes.

## Decided

- **Retention case for taken notes is checked after a `tick`.** v1 drops old taken notes inside `board take`
  (`src/server/drivers.cpp:3765-3766`); v2 does it in its tick (`app/bus/bus.cpp:1629`). Both drop at the same instant
  boundary (strictly after 30 days); the fixture ticks after each take so either placement passes. v1's quirk that an
  old taken note lingers until somebody takes another is not asserted.
- **The board bound and its refusal wording are recorded** (B1), as is v1.0.80's refusal of the 51st wake (W1).
  `overrides.json` names the row 3.9 difference for both: v2 accepts them.
- **Unknown-recipient wording is recorded above, not asserted**: it belongs to the send/addressing card; M3 checks
  only that nothing is kept.
- **Receipt allowance 256 bytes** is about three times v1's receipt, so a v2 receipt with an id, stage, times and
  session numbers fits; a kept 2048-byte body never does.
