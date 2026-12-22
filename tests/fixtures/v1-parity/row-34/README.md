# v1 parity fixture, PORTS row 34: Load (Command-L, `/load`) and the archive question

PORTS row 34 (v1.0.22 to 1.0.25): "Command-L and `/load` open the standard selector headed "Load Session"; archive asks
"Archive <name>?" (Enter/Escape, no buttons) with the selection sound". v2 home: S3 command table, A11 selector, spec
`docs/ui-spec/07-cards-menus-bars-b.md` 7.17 (Load) and `07-cards-menus-bars-a.md` 7.10 (archive modal). Done check:
`/load` and Command-L open the same selector; loading an archived session brings it back into the tab.

Every expected value is v1.0.80's (`6f6b54693`), read from main at `01058c7a` (`git show 01058c7a:<path>`), where
the cited code is the same. The data is invented (AI
`rowan`, sessions "first", "second", "third", "fourth", "Fix the CI", "Release notes"). Nothing secret, no credentials,
no remote access, no roster or identity.

## The PRs

| PR | merge on main | what it set |
|---|---|---|
| #986 | d4b808a53 | Command-L opens the AI's archived sessions; a Load names one and the server brings it back |
| #1030 | cde411e7a | the archive question's Enter plays the generic selection sound (`sounds.select`, the tab's bloop) alone |
| #1031 | b3fe54121 | the question is "Archive <session name>?" alone; Enter archives, Escape cancels; no buttons, a declaration with buttons refused |
| #1040 | 76328bf4f | `/load` is Command-L typed: the same modal, never sent to the AI |
| #1045 | e28660c7a | Load is the standard selector (the model picker's), for the current AI only, wrapping |
| #1052 | f6db6d072 | its heading reads "Load Session" |

## Cases and where each comes from (paths at 01058c7a, the same at v1.0.80)

`cases.json` holds 35 cases plus the selection sound's values.

Keys (`keys`, K1-K5)
- K1: `policy/rules/client/window.star:864` (`("Command+L", "archived_sessions")`), bound on an AI tab only at
  `:1272-1273`.
- K2, K3: the same lines: the binding is under `if state["tab"] == "ai"`, so terminal and sprint tabs leave it unbound.
- K4: `window.star:1344`: `repeating_keys` is every `select_tab` chord only, so a held Command-L opens nothing more (and
  `:855` "One step a press"). At v1.0.80 (6ae51a5ae) `repeating_keys` is empty by default (`window.star:1346`), so no
  chord repeats; Command-L still opens nothing more. In v2's dispatcher that is the `noop` intent.
- K5: the Alt column of `docs/ui-spec/10-keys-behaviour-a.md` (Command-L / Alt-L), in v2's chord translation.

Help row (`help_row`, H1): `window.star:79` (`(["/load"], "/load", "Load session")`), `:674`
(`row("session_load", ..., "Load session")`), `:495` (Conversation group, `session_load` first).

Prompt (`prompt`, P1-P6)
- P1, P2, P3: `window.star:1376-1379`: Enter or Command-Enter on `state["text"].strip() == "/load"` is `{"op": "load"}`,
  the same modal as Command-L (`src/view.cpp:900-915` `openArchivedSessions`, "The one path for both"). v1 test:
  `tests/window/test_session_menu.cpp:2290-2317` `slashLoadIsCommandL` (nothing sent, the draft emptied).
- P4: `window.star:157` (the words) and `:1420-1422` (a window command with words after it: a notice, the draft kept,
  nothing sent); test `slashLoadIsCommandL` last block (`draft == "/load please"`).
- P5: `src/view.cpp:905-907`: "The primary conversation is one session: it has no archived sessions."
- P6: `window.star:180-190` comment and `_COMMANDS` (`:221`): a slash line not in the table goes to the AI as a prompt.

Selector (`selector`, L1-L10): `window.star:1190-1245` (the `kind == "load"` branch of the one selector):
- heading `text.get("load_title", "Load Session")` (`:1205`; `policy/rules/config.json:602`);
- rows: the archived sessions as given (newest first, by label alone), `"action": "choose:" + id`, `"selected"` the lit
  one, `index` 0 when `choice_value` is not listed (`:1197-1204`, `:1228-1229`);
- empty line `load_empty` "No archived sessions" (`config.json:603`) only when the list is empty, `archived_end`, and
  not `archived_failed` (`:1206-1207`);
- wrap: `ui_flags.selector_wrap` (default true, `config.json:739`) and only once `archived_end` (`:1209`);
- keys: `Escape` `picker:close`, and with rows `ArrowUp`/`ArrowDown` `point:<id>`, `Enter` `choose:<lit id>`
  (`:1232-1243`); the picker keys Command-M and Command-E are not bound in Load (`if kind != "load"`, `:1234`), and every
  other shortcut but `select_tab` is dropped while it shows (`:1231`), so Command-L does not step rows
  (`selector_never_binds`).
- v1 tests: `test_session_menu.cpp:2326-2404` `archivedListLoads`, `:2438-2468` `loadListIsTheModelSelector`,
  `:2470-2492` `loadEmptyLineOnlyWhenEmpty`, `:2494-2530` `loadWrapsAndScrolls`.

Archive modal (`modal`, A1-A3; `modal_keys`, M1-M7)
- A1: `window.star:326-336` (`_MODAL_DEFAULTS`: `lines` [], `own_cue` False, `cancel_cue` True, `open_cue` False,
  `accept_cue` "confirm", `title_align` "center") and `:354` (`archive_session`: title "Archive {session}?", action
  `archive_session`, `accept_cue` "select", `open_cue` True).
- A2: `src/view.cpp:8905-8912`: `{session}` is the session menu's label, else `ui_text.session_unnamed` "new session"
  (`config.json:601`).
- A3: `src/window_app.cpp:273`: a declaration naming `buttons` is refused with that exact line.
- M1-M7: `window.star:296-310` comment ("Enter answers it, on its press, and Escape (or a press outside the card) backs
  out. A modal has no buttons and nothing on its card confirms"); test `test_session_menu.cpp:1901-1953`
  `archiveAsksFirst` (a press on the card does nothing; Y and N are not answers; Escape and a press outside back out);
  M7 (plain Enter only) is `docs/ui-spec/07-cards-menus-bars-a.md` 7.10 "Plain Enter (no modifier, press only)".
  Cues: Enter plays `accept_cue` "select" alone (#1030), backing out plays `sounds.cancel` (`cancel_cue`).
- `sounds`: `config.json:280-286`: `select` {42 ms, 710 to 510 Hz, gain 0.07}; `tab` is the name "select".

Load brings it back (`load_session`, B1-B3): `test_session_menu.cpp:2366-2390` (`archivedListLoads`: Enter sends a
Load naming session 2; once the server holds it again it shows, in the menu at its place by creation, between 1 and 4,
"fourth, second, first"); spec 7.17 "A load": "the session is open again under its own id", "A load of the session
already shown or already on its way does nothing". The server's side is `src/sync/hub.cpp:770-840` `Hub::loadSession`
(#986): the session is open again under its own id (B1); "session <id> is open already" refuses a load of an open one
(B2; the window never sends one); "no archived session <id>" refuses an id it does not hold (B3). The wording is v1's;
the v2 test checks only the refusal, since v2's Status carries its own words.

## Not in this fixture

The server's paging (`stepArchived`, a page at a time below the oldest held), the Load's pending page and queued
prompts listed in one notice, the session limit, and the clean-session close without asking (`ui_flags
.archive_clean_session_without_asking`, `cleanArchivesWithoutAsking`) belong to other rows; they are named here so the
port does not drop them.
