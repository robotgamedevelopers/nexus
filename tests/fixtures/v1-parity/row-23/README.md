# v1 parity fixture: PORTS row 23 (v1.0.69): stopped is the person's stop; turn-ended, session-broke, off-duty; human removed

PORTS row 23 (PORTS.md of the 1.0.73 sync): "stopped" is the person's stop in `who` and in friend notes; the old kind
splits into `turn-ended`, `session-broke`, `off-duty`; the `human` kind is removed; `notify` carries an old `stopped`
setting once and refuses unknown names with the list.

v1 sources (main, 01058c7a): 23925d62 (friend notes, hub), fa11243a (FriendPush.tla), 72367005 (StopGrey.tla),
4415e1e6 (docs, tools.json), 36629dbc (the notify carry); roadmap #1340, #1342. All data here is synthetic: invented AI
names (ada, bo, cy), an invented account (a@example.com), no time but relative offsets.

Each case below is v1's behaviour at release v1.0.80 (`6f6b54693`, `git show v1.0.80:<path>`). The lines cited are
main 01058c7a's (v1.0.73), where the cases were first written; every cited text is the same at v1.0.80, except that
v1.0.80 added the kind `stalled` (86902f63b), so `kinds.txt` and every kind list in `notify.tsv` end with it
(`v1.0.80:src/sync/friend_notes.cpp:12-14`, `v1.0.80:src/sync/hub.cpp:1052-1055` refusal and `:1071-1077` reply).

## Files

| file | what | v1 source |
|---|---|---|
| `kinds.txt` | the 19 notify kinds, in v1's order (the order `notify` lists them and the refusal names them) | `src/sync/friend_notes.cpp:12-14` (`kNames`), `src/sync/friend_notes.h:85-88` (`NoteKind`), tools.json notify text (4415e1e6) |
| `removed-kinds.txt` | names that are no kind any more: `human` | 23925d62 removes `Human`; `tests/store/durable_test.cpp:1585-1587` (`!kindNamed("human")`) |
| `changes.tsv` | X01-X15: one friend `ada` read twice (before, after); the events v1 tells, as `kind: line` | `src/sync/friend_notes.cpp:187-245` (`FriendNotes::changes`); asserted in `tests/store/durable_test.cpp:1258-1340` |
| `observe.tsv` | O01-O06: what a recipient (bo, cy) holds after `observe`, given its kinds off and whether it relies on ada | `src/sync/friend_notes.cpp:300-345` (`observe`, `reliedHardOffline` at 313: session-broke, off-duty, blocked break through a mute for a relied-on friend); `tests/store/durable_test.cpp:1430-1500` |
| `notify.tsv` | N01-N08: `nexus_bus_status` `notify`, `notify on <kinds>`, `notify off <kinds>` replies, exact | `src/sync/hub.cpp:1059-1102` (refusal wording at 1079, reply at 1100); `tests/store/durable_test.cpp:1700-1720` |
| `notify-carry.tsv` | C01-C05: the once-only carry of an old `stopped` setting to turn-ended, session-broke, off-duty | `src/sync/hub.cpp:299-337` (`carryNotifyKinds`, marker `nexus:notify-carried`), 1063 (carried before the first notify change); `tests/store/durable_test.cpp:1783-1825` (36629dbc) |
| `who.tsv` | W01-W06: `who` and `who <name>` for an AI the person stopped | `src/sync/hub.cpp:1117-1135` (head, `\tstopped` after an offline head at 1125, the explanation line at 1133), `src/sync/hub.cpp:1415-1425` (state `stopped`, `for Ns` from the stop); the `\tperson\t` line removed by 23925d62; `tests/store/durable_test.cpp:1128-1140` |

## Formats

`changes.tsv` and `observe.tsv` give a friend reading as `state|offline|off_duty|children`: `state` one of working,
idle, down, configured, stopped; `offline` the offline text (empty for online; `signed out of ...` makes it signed out);
`off_duty` `1` or empty; `children` a comma list of child labels. Every friend also has model `opus` and account
`a@example.com` (as the v1 test's `ai()` helper, `durable_test.cpp:1238-1245`). In the expected column `\n` is a newline
and `-` is nothing told.

`notify.tsv` is the whole reply text, `\n` a newline. `who.tsv` is substrings (`+` must appear, `!` must not), `\t`
a tab and `\n` a newline; times are not fixed there, only the shape.

`make_v1_notify.py` writes `kinds.txt` and `notify.tsv`: the kinds come from v1.0.80's own `friend_notes.cpp`, the
answer texts are transcribed from `hub.cpp`. Change either file only by running it; its head says how.

## Edge cases the fixture pins

- A turn the person's stop ends is the stop alone, never `turn-ended` (X11, O05; `models/FriendPush.tla`
  StopNotTurnEnded, fa11243a).
- A broken session is `session-broke`, never `turn-ended`, even from working (X09).
- A broken AI the person then stops is stopped, never `online` (X12; `friend_notes.cpp:238`).
- The stop's end, at the person's prompt, is told before the turn it opens (X14).
- Off duty is its own kind, `off-duty`, never `stopped` (X07).
- `human` is refused on and off with the full kind list (N02, N03); an unknown name likewise (N04); spaces around names
  are trimmed (N08).
- The old `stopped` setting is carried once per store; a `stopped` turned off later is never carried again (C01-C05).
