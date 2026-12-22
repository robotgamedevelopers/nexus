# v1 parity fixture, PORTS row 26: a cut turn's message, returned or given again

Row 26 of PORTS.md (v1.0.22, PR #1012, "nothing lost"): what nexus does with the messages from other AIs that were
written into a turn a restart of nexus cut. The behaviour is v1's at release v1.0.80 (`6f6b54693`), the same as at main
`01058c7a` (v1.0.73), where it was read with `git show 01058c7a:<path>` and the lines are cited. All names are invented (ada sends, bo receives, cy is a bystander).

## What the row says against what v1 does

The PORTS row reads "the return notice waits for the sender's conversation", and its done check says "the notice lands
in the sender's own conversation". That was #1012 at `cc2c5ff7a`. The same PR then removed the stored notice
(`bb8f09b5c`, "Cut-turn return, simplified: one RETURNED mark, told by the status and the friend note") and made the
mark name its sender (`727143aa3`, merged as `516ec569b`). v1 at `01058c7a` writes **nothing** into the sender's
conversation. The sender learns of a return two ways, neither needing a session: what the id's delivery status says,
and one friend-note line at its next turn. This fixture follows v1 as shipped, not the row's older wording (case R03
checks that no notice is written).

## Sources (main 01058c7a, the same at v1.0.80)

- `src/server/drivers.cpp` 1118-1141: at a restart, a turn left open has its bus messages either given again
  (`replayPrompt`, `putBack`) or, when the recipient AI is no longer in ais.json, returned (`returnCutMail`).
- `src/sync/hub.cpp` 2181-2216 `cutTurnMail`: which messages a cut turn held; marks them "again" once (`againKey`).
- `src/sync/hub.cpp` 2218-2222 `replayPrompt`: the suffix on a message given again (R14).
- `src/sync/hub.cpp` 2240-2256 `returnCutMail`: one record per message (the RETURNED mark), idempotent; the sender, if it
  is still an AI here and has not turned off ai-removed notes, gets `FriendNotes::returned`; nothing else is written.
- `src/sync/hub.cpp` 1949-1971 `returnedKey`/`returned`/`returnedTo`: the mark names message, cut session and sender, so
  any conversation of the sender reads it and no other AI does (R06, R07).
- `src/sync/hub.cpp` 2269-2283 `busDelivery`: RETURNED is answered first, by the asker's AI, whether or not the sending
  conversation or the recipient's session is still open (R06, R08).
- `src/sync/hub.cpp` 2318-2320: the "given again" sentence on a QUEUED status (R12).
- `src/sync/hub.cpp` 2329-2333 `returnedLine`: the RETURNED wording (R01, R04, R06).
- `src/sync/friend_notes.cpp` 382-397 `FriendNotes::returned`: the note line, counted once per message (R02, R11).
- Tests that pin it: `tests/server/notes_test.cpp` 1194-1244 (`cutTurnGivenAgainAtEveryBoundary`), 1305-1468
  (`twoInACutTurn`, `cutTurnReturnedAtEveryBoundary`, `cutTurnReturnedWithAFullStore`,
  `cutTurnReturnedReadFromAnotherConversation`, `cutTurnReturnedWithTheSenderGone`); `tests/store/durable_test.cpp`
  2086-2110 (the count, the mark's owner, "Nothing written to the sender's conversation").

## Scenarios (the inputs)

Every scenario starts as `twoInACutTurn` does: ada sends bo two messages (subjects One and Two), both given to bo in one
turn, and nexus stops with that turn open (never ended). Then nexus starts again:

| scenario | before the restart | asked |
|---|---|---|
| removed | bo removed from ais.json | ada, by each id; ada's notes |
| removed_restart_again | as removed, then one more restart | ada, by each id; ada's notes after the 2nd restart |
| other_conversation | ada's sending conversation closed, bo removed; ada opens a new one | ada's new conversation, by each id |
| other_conversation_bystander | as other_conversation | cy, by each id |
| recipient_closed | bo removed; after the restart bo's cut session is closed | ada, by each id |
| sender_gone | bo and ada both removed | ada, by each id; ada's notes |
| removed_one | as removed, but ada sent only One | ada's notes |
| kept | bo still an AI | ada by each id before bo's next turn; bo's driver input |
| kept_then_done | as kept, bo's next turn ends, then one more restart | bo's driver input after it |

## Cases

`cases.tsv`: case, scenario, check, expected (exact text; `\n` is a newline). 15 cases:

- R01 exact RETURNED status; R04 the same after a second restart (the mark is durable).
- R02 one note line counting 2; R11 the singular form (only "was" changes; "they ... them" is v1's wording as is).
- R03 nothing from nexus written into ada's conversation (the v1 behaviour that replaced the row's "notice").
- R05 a second restart counts nothing again (each message counted once, when marked).
- R06/R07 the mark is read by the sender AI from any of its conversations, and by no other AI (empty answer).
- R08 still RETURNED after the recipient's cut session is closed (v1 says "its recipient" there if the session is
  gone; only the prefix is pinned, as v1's own test does).
- R09/R10 sender removed too: the mark still reads RETURNED; no note is held for a sender that is gone.
- R12-R14 recipient kept: each message given again once, under its own id, with the replay suffix; until then its
  status says so.
- R15 once the replay's turn ends, a further restart gives nothing again.

Not driven: v1 suppresses the note when the sender turned off `ai-removed` notes (`notifyOff`, hub.cpp 2252); v2's
`app/bus` has no notify-kinds call on `BusEngine` to drive it.
