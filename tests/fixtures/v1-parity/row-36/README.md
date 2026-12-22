# v1 parity fixture: PORTS row 36

PORTS row 36 (v1.0.21–1.0.25): the prompt and the transcript. Paste or drop goes in as a quote; a lone pasted link goes
in plain; a person's bubble draws headings as the prompt did; nothing draws under the knight rider bar; the locked table
for `/` lines; the Disconnected outline holds still; the overlay is fully opaque. The v2 home is `app/window/transcript.cpp`
and `app/window/window_shell.cpp`, with spec sections `docs/ui-spec/05-prompt-entry.md` and `04-transcript.md`.

Every case is v1's behaviour at release v1.0.80 (`6f6b54693`), the same as on `main` at `01058c7a` (v1.0.73), read
from the merged PRs below with `git show`. Data
is synthetic: invented text, `example.com` links, no names, ids or secrets. The test that drives v2 with it is
`tests/behaviour/v1-parity/row-36/`.

| PR | merge | what it fixed | file here |
|---|---|---|---|
| #1039 | `d3400ba81` | Paste and drop into the prompt go in as a double-click quote | `paste.tsv` |
| #1048 | `280c38405` | A pasted link alone goes in plain, not quoted | `paste.tsv` |
| #1032 | `8b56758dc` | Person bubbles draw headings as the prompt showed them | `person_headings.tsv`, `settings.tsv` |
| #1055 | `bc872fa45` | Notices stay above the knight rider bar | `scanner_row.tsv` |
| #1023 | `645387427` | The locked table for `/` lines, the idle nudge, the still Disconnected outline | `slash_lines.tsv`, `slash_delivery.tsv`, `idle_nudge.tsv`, `settings.tsv` |
| #990 | `c19bb2924` | Docs match the code; the overlay is fully opaque | `settings.tsv` |

## Format

Tab-separated, one case per line, `#` lines are comments, and the first comment line in each file names the columns.
Fields use C escapes (`\n`, `\r`, `\t`, `\\`), and `<x*N>` stands for N `x` characters. Each row's last column
cites where in v1 the case comes from: a v1 test (file, function, and the PR's merge commit), or a v1 source line at
`01058c7a` for cases derived from the code.

## Sources at 01058c7a (the same at v1.0.80)

- Paste: `src/view.cpp:10339` `quoteIntoPrompt`; `:10368` `plainPastedLink` (trimmed of ` \t\r\n`, one line, one
  `chatLinks` link spanning the whole text); `:10380` `pasteAsQuote` (flag on, AI tab, not a link, first line past any
  line feeds does not start with `>`, not blank). `src/chat_selection.cpp:14-33` `quoteForPrompt` (trailing whitespace
  and leading line feeds dropped; `\n\n`, `\n` or nothing before it depending on how the text before the caret ends;
  `> ` per line, `>` for an empty one, `\r` dropped; one more `\n` at the end). `src/frame_host.h:289`
  `pastePreviewBytes = 4096` (a longer paste is an attachment `pasted.txt`, and the draft is unchanged).
  `src/chat_markdown.cpp:294-299` `chatLinks` (http, https and www autolinks only). Flags: `policy/rules/config.json:737-738`.
  v1 tests: `tests/window/test_input.cpp` `pasteQuotesAsADoubleClickDoes`, `typingDuringALoadKeepsTheDraft`.
- Person headings: `src/chat_markdown.cpp:213` `chatAsPrompt`; `src/window_app.cpp:1424` `bubbleParagraphs` (Person
  only, and only with `person_headings` "as_prompt"); `:543` the refusal wording. v1 test: `tests/window/reading_test.cpp`
  `personHeadingsAsPrompt`.
- Knight rider row: `src/view.cpp` at `bc872fa45` lines 5493-5558 (`afterTranscript` set by a growing reply,
  "Compacting…", a problem line, sign-in feedback, the cut line, out of credits) and 5790-5792 (`lastIsPerson`,
  `ownLine`); the same at `01058c7a` lines 5747 and 6084. v1 test: `tests/window/test_input.cpp`
  `nothingDrawsUnderTheScanner`. The rule, in the scanner_row.tsv header: the bar shares its row with the person's
  bubbles only when nothing is drawn after the transcript and the strip fits beside them. Anything drawn after the
  transcript stands above the bar.
- `/` lines: `policy/rules/client/window.star:191-229` `_COMMANDS`, `:239-241` `_nexus_command`, `:1444`
  `hold_on_enter` rows for everything that is not a command. v1 test: `tests/policy/take_queue.cpp`.
- Idle nudge: v1 test `tests/window/test_input.cpp` `idleNudgeFlashesTheStoppedCell` (645387427).
- Disconnected outline: `policy/rules/config.json:354` `disconnected_outline_still` true; v1 test
  `tests/window/test_disconnected.cpp` `stillFramesWhileDisconnectedAndConnected` (one solid outline, unchanged over 600
  frames).
- Overlay: `policy/rules/client/window.star:1149` (`overlay_opacity` fallback 1), `policy/rules/config.json:132`,
  `src/style.h:85` `kOverlayOpacity = 1.0f`. v1 test: `tests/policy/overlay_opacity.cpp`.

## Not covered as a case

- Text dropped on the window (`View::dropText`, `src/main.cpp`) takes the paste path in v1, so the paste cases stand
  for it as well.
- The geometric v1 check that no text rect meets the lamps' rect needs a v2 frame that lays out the transcript and the
  bar together. v2 has none yet (`WindowShell::render_active_frame` draws only the panel widget tree), so
  `scanner_row.tsv` holds the decision the layout makes.
- `slash_delivery.tsv` holds the delivery rows for `/` lines as data for the port. v2 has no prompt-key plan to drive
  yet, so the test checks the command split (`slash_lines.tsv`) only.
