# v1 parity fixture: notices

This fixture records v1's behaviour at release v1.0.80 (`6f6b54693`) for:

- `nexus_bus_status` action `notify`: showing the kinds an AI gets, and turning kinds on or off.
- The friend notices that nexus holds for an AI and hands over with its next turn. The block starts `Your friends since your last turn:` and has one line for each change. The kinds are working, turn-ended, session-broke, off-duty, stopped, credits, credits-low, online, account, model, goal, compaction, ai-added, ai-removed, restart, delivery, wake-from-others, blocked and stalled (stalled is new in v1.0.80, 86902f63b).

All names, accounts, ids and times are invented. The acceptance test is `tests/behaviour/v1-parity/notices/`.

## Files

| file | cases | how the expected outputs were made |
|---|---|---|
| `notes.jsonl` | 39 scenarios, 60 checked results | **Run, not transcribed.** `gen_v1_notes_fixture.cpp` was built against v1's own `src/sync/friend_notes.{h,cpp}`, first at `01058c7a` on amd-2, then again at v1.0.80 on hulk, where its output was the same bytes. Each `expect` is what v1 returned. |
| `notify.jsonl` | 22 calls in one sequence, plus 1 restart step | Transcribed by `make_v1_transcribed.py` from `src/sync/hub.cpp:1059-1098` and the driver checks. The Hub needs the whole store, so it could not be run standalone. |
| `prompt.jsonl` | 12 | Transcribed by `make_v1_transcribed.py` from `Hub::notesBlock`, `deliverBus`, `wakeWithNotes` and `notesGivable`. |

To regenerate `notes.jsonl`, build from the root of a v1.0.80 checkout. The generator needs only `friend_notes.cpp` and the inline `busSentLine` in `bus_peer.h`:

    c++ -std=c++20 -I src -I . tests/fixtures/v1-parity/notices/gen_v1_notes_fixture.cpp src/sync/friend_notes.cpp -o gen && ./gen > notes.jsonl

## v1 behaviour the cases pin, with sources

Unless a path is given, `hub.cpp` is `src/sync/hub.cpp` and `friend_notes.*` is `src/sync/friend_notes.*`. Line numbers are at `01058c7a` (v1.0.73), where the cases were first written; the cited code says the same at v1.0.80 except the kind list, which gained `stalled` (`v1.0.80:src/sync/friend_notes.cpp:12-14`).

### notify (`hub.cpp:1059-1098`)

- **Showing.** `{"action":"notify"}` answers:

  `Friend notes you get: <on kinds, ", ">.\nOff: <off kinds, ", ">.`

  Either list is `none` when empty. Both lists follow the NoteKind order (`friend_notes.cpp:12-14`), never the order the caller gave.
- **Turning kinds on or off.** `on` / `off` take a comma list of kinds and answer with the same text as showing, after the change.
  - Every kind is on until it is turned off.
  - The choice is per AI. It is kept in the store under `nexus:notify:<ai>:<kind>` (`hub.cpp:1084-1088`) and survives a restart (`tests/store/durable_test.cpp:1716-1723`).
  - Turning a kind off also lets go any held notes of that kind (`FriendNotes::turnedOff`, `friend_notes.cpp:406-412`).
- **Unknown kind.** The whole call is refused and nothing changes:

  `No kind named "<kind>". The kinds: <all 19, ", ">.`

  `human`, removed on 2026-12-11, is refused the same way. **v1 returns this as an ordinary result, not as an error** (`src/server/drivers.cpp:2653,2686`: only `error` sets isError). The fixture keeps `is_error:false`.
- **Driver checks.** These come from the Claude driver, `drivers/claude/src/bus-sender.ts:54-55`, and the rpc driver, `drivers/rpc/nexus_rpc/bus_tool.py:145-148`.
  - Giving both `on` and `off`, or either one with another action, is an error:

    `Give the notify action one of on or off, or neither to see your settings.`

    The wording is the Claude driver's.
  - A list that does not match `^[a-z-]+(?:,[a-z-]+)*$` or is longer than 256 characters is an error. The wording depends on the harness, so the fixture leaves `text:null`: any text is accepted as long as `isError` is true.
- **`wake-from-others`.** It is a setting in the same list. No change is ever told by it (`friend_notes.h:83-90`).
- **Not ported (left out on purpose).** `Hub::carryNotifyKinds` carried pre-2026-12-11 stores across the change of `stopped`. It migrates v1 store data and is not behaviour an AI sees.

### Notice lines, one per kind (`FriendNotes::changes`, `friend_notes.cpp:171-279`)

**Capitalisation is part of the wording.** Some lines use the AI's name exactly as it is (`ada`). Others capitalise its first letter with `displayAiName` (`Ada`). The fixture keeps each one as v1 says it.

| kind | line |
|---|---|
| working | `ada started working.` |
| turn-ended | `ada finished its turn and is at rest.` |
| session-broke | Driver down: `Ada offline (driver down); <n children> (<offline>).` (the `(<offline>)` part only when there is a cause)<br>Signed out: `Ada offline (signed out of …); <n children>.` |
| off-duty | `Ada is off duty; <n children>.` |
| stopped | When the stop begins: `ada is stopped: nexus holds what you send it until the person prompts it; do not wait on it.`<br>When the person's prompt ends it: `ada was prompted again: its stop is over.`<br>A stop is never reported as a turn ending. |
| credits | Out of credits: `Ada offline for credits; <n children>[, on <account>], back <UTC>.` The ending is `no reset time known.` when there is no reset time.<br>At 0%: `Ada has 0% of its credits left[ on <account>]; <n children>.` This is said once; going out of credits afterwards is not told again. |
| credits-low | `ada has <p>% of its credits left[ on <account>].` Told when under 10%, once per AI and account, until credits are back at 10% or above. |
| online | `Ada is back online.` or `Ada is back online (has credits again).` Never said for an AI that is now stopped. |
| account | `ada switched to account <account>.` |
| model | `ada now runs <model>[, effort <effort>].` A cleared model reads `its default model`; a cleared effort reads `effort default`. Not said while the AI is configured. |
| goal | `ada set its goal: <goal>` (**no final period**) or `ada's goal was cleared.` |
| compaction | `ada's context was compacted or cleared: it may have lost what it knew.` |
| ai-added | `New AI joined: cy (harness claude, model opus). Say hello.` The parenthesis is left out when neither is known. |
| ai-removed | `ada was removed from this nexus.` When the recipient's messages to it were returned, `… N of your messages to it was/were returned: …` (`friend_notes.cpp:382-397`). |
| restart | `ada's driver was restarted to recover it: its background work may be gone.` |
| delivery | Only to the sender: `Your message <id> to <ai> has not reached its turn after 10 minutes.` Later, `… has now reached its turn.` |
| blocked | `Ada is waiting on a prompt; <n children>.` and later `Ada is past its prompt.` |
| wake-from-others | Never a line. |
| stalled | New in v1.0.80 and in no case here: told to each admin AI alone, at once, when an AI's turn stalls (`Ada is stalled: …`) and when it no longer is (`v1.0.80:src/sync/friend_notes.cpp:296-319`). |

`<n children>` is `zero children running`, `1 child running` or `N children running` (`friend_notes.cpp:112-116`).

### The block (`FriendNotes::ready`, `friend_notes.cpp:349-374`)

- **Header and lines.** The block is `Your friends since your last turn:`, then `\n- <line>` for each held change, in the order the changes came.
- **New AIs.** A new AI is its own note. It comes first, at once, and is never merged with other changes.
- **Timing.**
  - Changes are held until 30 s after the first one (`kCoalesceMs`).
  - A hard availability change ends that wait at once: session-broke, off-duty, credits, online or blocked (`friend_notes.cpp:99-102`).
- **Working and idle flips.** These are one line per friend: `ada is <working|idle> since <UTC> (it went between working and idle N times since your last turn).`
- **Repeated outages.** A friend that went offline twice or more, or was restarted twice or more, gets one line, placed where its last change stands (`friend_notes.cpp:57-97`).
- **Too many changes.** At most 50 changes are held. Earlier ones are dropped and the block says `- (N earlier changes let go)`.
- **Who gets a change.**
  - Never the AI the change is about.
  - A kind the recipient turned off is dropped before it is held.
  - The exception: session-broke, off-duty and blocked about an AI the recipient relies on are delivered even when that kind is off.
- **Clearing.** `given` clears the held changes only once they were ready. A refused delivery keeps them.

### Riding the next turn (`hub.cpp`)

- **Where the notes go.** They are appended to the turn's prompt:

  `<prompt text>\n\nnexus friend status (from nexus itself; no reply is needed):\n\n<note>[\n\n<note>…]`

  (`kNotesHeading`, `friend_notes.h:69-71`; `notesBlock`, `hub.cpp:1546-1550`.) This applies to a person's prompt (`hub.cpp:603-609`) and to another AI's message, after its header (`hub.cpp:1829-1836`).
- **When they do not ride.**
  - A slash command does not carry them.
  - They never go into a running turn, and never behind queued prompts (`notesGivable`, `hub.cpp:1521-1527`).
  - They are never drawn for the person.
- **ai-added wakes idle AIs.** It is the only kind that gives an AI a turn of its own. It wakes every AI that is not working with a bus message from sender `friends`:

  `nexus friend status (from nexus itself; no reply is needed)\n\n<notes>`

  This heading has **no colon** (`wakeWithNotes`, `hub.cpp:1553-1572`).
