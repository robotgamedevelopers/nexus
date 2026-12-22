# v1 parity fixture: PORTS row 33, sessions in a tab

PORTS row 33 (v1.0.18 to v1.0.23): several live sessions per AI (Command-N); the session menu under the tab
(Command-Up/Down, wrapping, Command-Enter/Escape); every session named on the server (`/name`, bare `/name` answers,
`/name clear`); the tab shows the AI's name only; Command-W archives (asks only when dirty); the opening prompt is
hidden and leaves the session clean; per-session scroll and find state; switches are complete in their first frame.

PRs: #934 (fb90eb22c), #940 (0f847afae), #941 (5ff8dba62), #942 (2802a4564), #944 (04523ae9a), #985 (a8e99ce8d),
#996 (21ec30c59), #1003 (0aa694345), #1011 (ab2dee622), #1021 (f87a9817d), #1022 (6d328c62a), #1024 (dfa0099e8),
#1027 (064f3f006), #1029 (97abf7659), #1047 (49f66cf74), #1049 (476f736f4).

Every expected value is v1's behaviour as release v1.0.80 (`6f6b54693`) has it, the same as main `01058c7a`
(v1.0.73), read with `git show 01058c7a:<path>`;
each case carries a `cite` with the file and lines. All names, ids and texts are invented examples.

One later v1 change is in: Command-W on an AI's last live session clears it (what `/clear` does) and asks
"Clear <session name>?" when dirty (2026-12-08, `src/view.cpp:8856-8913`); in 1.0.18 to 1.0.23 it did nothing.

## Files and drives

Each file names its `drive`: the v2 Starlark module and function the test calls with each case's `args`. The answer
must hold everything `expect` says (a subset match: keys the case does not name are free; arrays match in length and
order). To port the row, make each drive answer. If v2 puts a function elsewhere, change `drive`, never `expect`.

| File | Cases | Drive | What it pins (main 01058c7a, the same at v1.0.80) |
|---|---|---|---|
| `keys.json` | 7 | `scripts/views/workspace.star` `dispatch_key` | Command-N makes, never on repeat; Command-Up/Down on AI tabs only; Command-W archives on an AI tab (`policy/rules/client/window.star:848-859, 1265-1271`) |
| `tab_title.json` | 2 | `scripts/views/workspace.star` `format_tab_title` | the tab is the AI's name alone (#985) |
| `session_menu.json` | 18 | `scripts/views/workspace.star` `session_menu_key` | open one step from the shown row, wrap both ways, Enter/Command-Enter pick, Escape/Command-Escape close, other keys modal, Command-N/W pass, Command-W on the lit row (`src/session_menu.h:177-219, 295-300`; `src/view.cpp:10659-10860`) |
| `session_label.json` | 8 | `scripts/views/sessions.star` `session_label` | own name, harness's, prompt's, fallback; the opening prompt names nothing (`src/sync/tab_sessions.cpp:86-103`) |
| `short_name.json` | 6 | `scripts/views/sessions.star` `session_short_name` | first non-blank line, 48 characters, U+2026 (`src/sync/tab_sessions.cpp:65-84`) |
| `session_rows.json` | 3 | `scripts/views/sessions.star` `session_rows` | newest first, shown marked, none for `@primary` (`src/sync/tab_sessions.cpp:105-113`) |
| `new_session.json` | 6 | `scripts/views/sessions.star` `new_session` | the create, the awaited mark, the refusals and their exact words, limit 16 (`src/sync/tab_sessions.cpp:14-38`, `src/sync/hub.h:247`) |
| `name_command.json` | 9 | `scripts/policy/sessions.star` `session_command` | `/name <words>`, `/name clear`, bare `/name` notice with Markdown escaping (`policy/rules/server/conversation.star:5-8, 148-205`) |
| `close_key.json` | 14 | `scripts/views/sessions.star` `close_session_key` | Command-W decision table: new page, archive clean, ask when dirty with "Archive <name>?", last session clears, close tab (`src/view.cpp:8875-8913`, `window.star:354, 358`) |
| `clean_step.json` | 10 | `scripts/policy/sessions.star` `session_clean_after` | the server's clean flag (`src/sync/hub.cpp:174-193`, `src/sync/sessions.h:188-190`, `docs/formats.md:598-610`) |
| `clean_view.json` | 7 | `scripts/views/sessions.star` `archives_without_asking` | the window's clean judgement, opening prompt excepted (`src/sync/sessions.h:211-240`) |
| `walk.json` | 17 steps | `scripts/views/sessions.star` `session_event` | the row's done check, end to end (below) |

107 cases in all (90 cases and 17 walk steps).

`scripts/views/sessions.star` and `scripts/policy/sessions.star` are proposed homes: v2 at `2542e007f` has neither, and
PORTS names `scripts/views/workspace.star` (session menu), A2 `kSessionNames`/`kSessionClean`/`kSessionArchived` and A10
session records as the row's home. The server-side drives (`/name`, the clean flag) may be backed by C++ (A2/A10)
behind a Starlark seam; the walk's `session_event` stands for the window and server together.

## The walk (`walk.json`)

Initial: AI `ada` (tab "Ada"), one live session 1 that holds history (not clean), shown. Steps:

1. `/name Tune the solver`: the server names session 1; its row reads "Tune the solver"; the tab stays "Ada".
2. bare `/name`: a notice `**Name**\nTune the solver`.
3. and 4. scroll session 1 to its top, open find on "apple".
5. Command-N: a create copying session 1; the tab awaits a session above id 1; the new page is shown at once with
   its own output state (at the end, no find bar).
6. Command-N again while awaiting: nothing sent, nothing said.
7. The server makes session 2: shown; rows `[2 "new session" clean, 1 "Tune the solver"]`; the opening prompt
   "Let's begin" goes to session 2 once, marked opening and hidden, and no person entry is visible.
8. The AI's answer to the opening: session 2 stays clean (#1024).
9. to 11. Command-Down three times: the menu opens lit on row 1 (one step down from the shown row 0), wraps to row 0,
   then row 1; the shown session does not change while the light moves.
12. Command-Enter: session 1 shown, its scroll at the top and its find bar on "apple" again in this same step.
13. Command-Down: lit row 0 (session 2), wrapping from the shown row 1.
14. Command-W: passes the menu, archives the lit session 2 with no question (clean); only session 1 is live.
15. A draft is typed. 16. Command-W on the last, dirty session: the modal `clear_session` "Clear Tune the solver?".
17. Escape: the modal goes and nothing changes.

## Not pinned here

Cues and sounds, the menu's shape and drawing (#1021, #996 zoom and fade), pointer gestures, the hidden-page
mechanics of PageQueue's failure path (the opening dropped, typed entries back to the held bubble), and frame-level
first-frame rendering (#1047) beyond the walk's "the switch step answers the target's own output state". Those are
window-test material once v2's window draws sessions.
