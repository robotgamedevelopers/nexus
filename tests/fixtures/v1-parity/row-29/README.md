# v1 parity fixture: PORTS row 29

Row 29 of PORTS.md (v1.0.21, PR #968 "Notes and attention per session: scheduled and the notification's click",
commit 9df3255ca, merged as 39209da3f): with several sessions of one AI, a wake the AI set for itself comes back to
the session it was set in, `scheduled` says which of its own wakes come back to another session, and a notification's
click shows the session it is about. v2 home: `app/bus/scheduler.cpp` (wakes) and A11 (the window's click).

Expected behaviour is v1.0.80's (`6f6b54693`), the same as main `01058c7a`'s (v1.0.73), where it was read with
`git show 01058c7a:<path>` and the lines are cited. Every name, id
and time here is invented.

| File | Cases | What | v1 source (01058c7a; the same at v1.0.80) |
|---|---|---|---|
| `wake-routing.tsv` | 6 | The session a fired wake goes to | `src/sync/hub.cpp:1869-1877` `Hub::wakeSession`; `src/server/drivers.cpp:3566-3567`; `AGENTS.md:278`; `tests/server/notes_test.cpp:1925-1975` `wakeBackToItsSession` |
| `scheduled-marks.tsv` | 5 | Which `scheduled` lines say `set in another session` | `src/sync/notes.cpp:465-483` `scheduledText` (clause 478-479); `docs/notes.md:58-69`; `tests/server/notes_test.cpp:284-296` |
| `notification-click.tsv` | 2 | A notification click on an AI's other session | `src/frame_host.cpp:2538-2556` `FrameHost::showSession`; `tests/window/test_frame_host.cpp:1402-1454` `notificationClickShowsItsSession` |

The rule, in v1's words (AGENTS.md:278): "a wake an AI sets for itself comes back to the session it was set in while
that session is open, else to the continuing one". Messages and wakes from other AIs go to the continuing session (the
AI's first open session). `Hub::wakeSession` applies to every self-wake, one-shot or timer (drivers.cpp:3567 passes
`w.session` whenever `w.author == w.to`).

`scheduled`'s mark (notes.cpp:478-479) is on a line only when all hold: the asking session is known (non-zero), the
wake's author and recipient are the asking AI, the wake records a session, and that session is not the asking one.
v1's whole line is `<id>  <due UTC>  to yourself[  every <d>][  key <k>]  set in another session  <subject first line>`
(two-space separated, after `Pending <n>`). v2's `scheduled` has its own line format (tabs, `(set in another
session)`); this fixture holds v2 to the mark's presence per line, not to v1's line format, which is not row 29's
change.

Labels: `A1` ada's continuing (first) session, `A2` her second, `B1` bo's session, `S99` a session no tab can show.
