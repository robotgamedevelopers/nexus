# v1 parity fixture: PORTS row 46

Row 46 of the sync's PORTS table: v1.0.23, main PR #1029 (merge `97abf7659`, branch `rowan/v1-bar-per-session`,
commit `1dc535c60` "A session's output window state goes with the session: scroll, find bar, open details").
Behaviour: switching an AI tab between sessions puts back exactly what that session's output window had; the prompt
and its draft are separate. v2 home: A11 `app/window/transcript.cpp` / `app/window/window_shell.cpp`, A10.

`cases.txt` is v1's expected behaviour as data, read by `tests/behaviour/v1-parity/row-46/`. Its grammar is in its
header. All data is synthetic (an invented AI "Wren", session ids 101 and 102, made-up queries and offsets).

## Sources (main `01058c7a`, the same at v1.0.80, `6f6b54693`)

| Case | What it pins | Source |
|---|---|---|
| `never_shown_defaults` | A session never shown in the tab opens at its newest entry (following), nothing open, no find bar | `src/view.cpp:2503-2507` (followSession comment), `src/view.h:970` (`SessionOutput::scroll = -1`, kAtEnd), `tests/window/test_session_menu.cpp:1331` |
| `round_trip_v1_test` | v1's own case: A at top with find "apple" and details 3; B at end with none; A, B, A, B each restores its own | `tests/window/test_session_menu.cpp:1307-1349` (`eachSessionKeepsItsOutputWindow`) |
| `each_keeps_its_own` | Both sessions hold distinct scroll, query and detail sets; none shared | `src/view.h:963-976` (`SessionOutput`, `sessionOutputs`, `outputSession`), `src/view.cpp:2508-2552` |
| `find_closed_where_none` | The find bar is closed in a session that had none and reopens with its query in the one that had it | `AGENTS.md:425` ("closed in a session that had none"), `src/view.cpp:2540-2549` |
| `close_find_is_per_session` | Closing the find bar in one session leaves the other's open | `src/view.cpp:2530` (`leaving.find` only while open), `:2540-2549` |
| `following_comes_back_following` | Scrolled up then back to the end is following, and comes back following; another session's offset is its own | `AGENTS.md:425` ("at its end, following, or scrolled up where it was"), `src/view.h:970`, `:1163` |
| `hide_anchor_per_session` | The hide-mode anchor is per session | `src/view.cpp:2521`, `:2538` (`leaving.anchor` / `coming.anchor`) |
| `prompt_is_separate` | The draft is not part of the output window; it keeps the draft swap (each session its own draft) | `AGENTS.md:425` ("The prompt field and its draft are not part of this"), `AGENTS.md` "Sessions" ("Each session keeps its own draft") |
| `selection_not_kept` | The output's text selection is not kept: cleared when the transcript changes, so it is gone after a switch and back | `AGENTS.md:425` ("The text selection in the output is not kept") |

Not cases here, by design: the knight rider bar per session (`eachSessionHasItsOwnScanner`) and the held/queued/sending
bubbles per session (`eachSessionKeepsItsOwnQueue`) came in the same PR but are other PORTS rows' behaviour (cursor and
queue); the dropping of an archived session's kept output (`src/view.cpp`, `erase_if(view.sessionOutputs ...)`) is a
memory bound with no visible output.
