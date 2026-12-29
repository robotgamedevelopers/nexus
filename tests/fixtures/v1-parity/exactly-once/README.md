# v1 parity fixture, roadmap row 2.10 (t-sp-exactly-once): a message from another AI, given exactly once

The suite is `tests/behaviour/v1-parity/exactly-once/exactly_once_test.cpp`. It records no v1 answers: each case states
one clause of the row against v2's DriverSessionManager and BusEngine, and the v1.0.80 behaviour it follows is below,
read with `git show v1.0.80:<path>`. All names are invented (ada sends, bo receives).

## Where v1 keeps a message from another AI

Native mail is the hub's and the supervisor's, not `src/server/bus_*.cpp` (that is the outside nova-bus).

| stage | set at | kept |
|---|---|---|
| held by nexus | `src/sync/hub.cpp:1811-1821` deliverBus, reasons `:2077-2107` | `heldKey` with the Bus entry and prompt, one record |
| given to the driver (QUEUED, next turn) | `hub.cpp:1848-1858` deliverBus, `:2109-2150` deliverHeld | `mailKey` with the driver's `DriverState` (`waiting`, or `openTurn` and `turnMail`), one record |
| written into the running turn | `src/server/supervisor.cpp:1763-1816` (only while Working, the driver steers, nothing waits ahead, on duty, not stopped) | in memory (`written_`) |
| delivered | `src/server/drivers.cpp:2369` -> `hub.cpp:2152-2165` busWritten | `deliveredKey`, in the same store batch as the above (`drivers.cpp:2142-2151`; one sync a batch, `src/store/store.h:254-256`; nothing reaches a driver before that sync, `src/server/drivers.h:368-370`) |
| taken in by the harness | the driver's `queue` line, `supervisor.cpp:1582-1656` | in memory |
| wake failed | `drivers.cpp:2372-2378` -> `hub.cpp:2252-2262` | `wakeFailedKey` |
| given again after a restart | `hub.cpp:2176-2211` cutTurnMail | `againKey`; delivered means delivered > again (`hub.cpp:1968-1970`) |
| returned | `hub.cpp:2235-2250` | `returnedKey` |

The sender's receipt (`hub.cpp:2264-2348` busDelivery; send receipt `drivers.cpp:3441-3444`): RETURNED; WRITTEN ("... but
bo's harness has not taken it in ...", `:2314-2318`, release 1.0.77 `9aa0d3be4`); DELIVERED (`:2319-2320`); QUEUED since
... nexus holds it (`:2321-2331`); QUEUED ... given to bo's driver, for its next turn, with STOPPED, "A restart of nexus
cut the turn it was written in, so bo may not have read it; nexus gives it again." (`:2340-2342`), or WAKE FAILED
after it (`:2332-2346`). An id with no record: "No message with that id was sent from this conversation's AI." at once
(`hub.cpp:1221-1222`; v2's engine says the same, `UnifiedServerEngine::handle_rpc_inner` in `app/engine/engine.cpp`).

Tests that pin it: `tests/store/durable_test.cpp:1944` test_native_bus_held (every receipt word for word; WRITTEN at
2052-2064; cutTurnMail, againKey, replayPrompt, RETURNED at 2104-2168); `tests/server/notes_test.cpp` 1195
cutTurnGivenAgainAtEveryBoundary, 2664 heldTurnShownWhileItTalks, 2780 stopDropsGivenBackSteers, 3079 stopStaysStopped;
`tests/server/supervisor_test.cpp` 251 testProtocol (270-292), 3874 testBlankSlateDropsGivenBackSteers, 5119
testSteering (give-back at a stop 5220-5236); `drivers/rpc/test_driver.py:1972`
test_steer_not_taken_stays_queued_at_a_stop.

## The four clauses, and the cases

1. **One transaction.** v1 writes the driver's turn mail and the delivered mark in one batch, so no crash leaves one
   without the other. A restart that finds a turn still open gives every message of it again, once, with
   `replayPrompt`'s words ("(From nexus: this message is given to you again. A restart of nexus cut the turn it was
   first given in, ...)", `hub.cpp:2213-2217`), and the receipt says "nexus gives it again" until then. A turn that
   ended is never given again (row 26's `kept_then_done`, `tests/fixtures/v1-parity/row-26`).
   Cases `1-crash-none` (no crash), then `1-crash-before-commit`, `1-crash-before-given`, `1-crash-cut-turn` and
   `1-crash-after-turn-ended`: nexus dies after each durable write of a send and its turn in turn, and each crash
   point is sorted into the case of what it turned out to be, one check per property over all its points, so neither
   the count of checks nor the names depend on how many durable writes v2's send path makes. Case `1-steer-unwritten-then-crash`: a steer the bus has marked while the driver still holds it
   unwritten; v1 never marks what it has not written (what does not go at once waits durably in `waiting`).
2. **A steer into a turn that is then stopped goes back to held.** v1 `Supervisor::giveBack`
   (`supervisor.cpp:1684-1730`): at the stopped turn's done, what was written and not taken in is dropped unless it is
   another AI's message (`sync::keptByStop`); that is put back first in `waiting`, durable, held while the AI is
   stopped, and goes after the person's next prompt, which goes first. Taken in, it is not given back (Claude driver
   `drivers/claude/src/driver.ts:2647-2655`). v1's receipt then still says DELIVERED (no v1 test pins it); the row asks
   for held, so these cases ask for STOPPED and not DELIVERED. A turn that ends by itself with a steer untaken gives
   it back the same way, as another AI's message. Cases `2-written-untaken-receipt`, `2-stop-written-untaken`,
   `2-stop-taken`, `2-stop-unwritten`, `2-turn-ends-untaken`.
   The bus counts such a message Delivered, so that it is not given twice; its receipt says where the driver has it
   (`engine::held_mail`, `broker::v1_stage_line`).
   Not covered here: v1 loses an untaken message when the stopped driver misses the 10 s deadline or dies
   (`supervisor.cpp:1732-1742` cutWritten, a log line only); the row's held covers that too, and it belongs with the
   restart walk (`rowan/v2-restart-walk`).
3. **An unknown stage is reported without waiting for new mail.** v1 has no unknown stage: every stage above is
   durable or rebuilt at start, and a query answers at once. v2's BusEngine marks a taken message Unknown when a
   session that does not confirm acceptance loses its driver (`BusEngine::reconcile_state_locked`, `app/bus/bus.cpp`);
   it tells the recipient only inside the next batch of new mail (`BusEngine::dispatch_session`, after its
   `if (batch.empty()) return`). Case
   `3-unknown-reported-without-new-mail`.
4. **A turn's end is matched to its turn id, as v1 matches it.** v1 numbers turns and never reuses a number. A text,
   tool or done for a turn not open is a protocol break: the open turn is abandoned and the driver ended
   (`supervisor.cpp:1501-1503`; `tests/server/supervisor_test.cpp` testProtocol 270-285). An error naming a turn not
   open is dropped (`:1391`); an error naming no turn is a notice and the turn goes on (`:1371-1373`). v1's rpc driver
   matches every ACP answer to its call: a steer's answer marks that steer taken or refused and the turn reads on
   (`drivers/rpc/nexus_rpc/driver.py:472-503`); an answer with an id no call used raises "The harness returned an
   unexpected response ID." and fails the turn (`:539-540`); a turn ends on its own `session/prompt` answer
   (`backends.py:2706`). Cases `4-done-other-turn`, `4-error-other-turn`, `4-error-no-turn` (each with the turn's own
   end as a control), `4-acp-steer-refused`, `4-acp-steer-answered`, `4-acp-stray-error`, `4-acp-stray-result`.

## How the suite keeps itself honest

- A crash is `MemFs::kill()`: every disk operation after it fails (not only writes and syncs), and the host refuses
  every driver write. Crash points are counted at every durable sync of a file or a directory.
- The sweep must reach both a crash that cut bo's turn with the message in it and one after that turn ended, or the
  rig fails (a SETUP, never counted), so the cut-turn and ended-turn checks cannot pass empty.
- The card is built on `../../../behaviour/v1-parity/common/v1_check.h`: CHECK_V1 is a v1 behaviour and is counted;
  SETUP (a step a case needs before it can state anything, such as a session record without its open turn) ends the
  run with exit 2 and no PARITY line, so the inverse step fails by name. `kExpectedFail` in the card lists exactly the
  cases v2 fails today.
