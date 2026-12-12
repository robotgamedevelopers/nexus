# The frame budget

The client runs at 120 Hz: every frame's work on the main thread fits in 8.3 ms, and anything that waits runs off
that thread (AGENTS.md, Display). Two things keep it so: the hitch detector, always on in the window, and the
frame-budget test, which fails on any frame over budget.

## The hitch detector

`src/hitch.h` (library `nexus_hitch`, no Prax and no system calls of its own). The window owns one
`HitchDetector`, made with a monotonic clock and a log line writer that the caller passes in, so its unit tests run on
a fake clock (`tests/window/test_hitch.cpp`, label `unit`).

- **Budget.** `1000 / refresh rate` ms: the main display's refresh rate as Prax reports it (`PrAppDisplayInfo::refreshRate`),
  read when the window opens and again when the displays change; 120 Hz when Prax reports none.
- **A frame.** `begin()` as the frame starts, before its work (after Prax's swap chain wait, which is not work), and
  `end()` when it is rendered. The work is the time between them; the interval is the time from the last frame's
  start, vsync to vsync. Work over budget is a hitch.
- **Phases.** `HitchScope scope(&detector, Phase::X)` around each part of the frame, or `add(phase, ms)` for a time
  measured elsewhere (Prax's own trace: rounds are `layout`, scene and play are `draw`, render is `present`). The
  phases are `input`, `terminals` (foreground and labels), `keep` (preferences), `sync apply` (the link's state into
  the model), `board`, `layout`, `draw`, `present`, `terminal tab N` (each terminal tab's own service and show),
  `other`. Work outside a frame, such as an event between frames, counts toward the next frame. Up to 16 phases a
  frame are kept; the rest are summed into `other`.
- **Memory.** A ring of the last 64 hitches, fixed in size: no allocation per frame. `hitch(i)`, `held()`,
  `hitches()`, `frames()` and `worst()` read it, for tests.
- **Log.** One line per hitch on stderr, at most one a second; a line after a quiet second counts the hitches it did
  not print. For example:
  `nexus: hitch: frame 7 took 37.71 ms of main-thread work (budget 8.33 ms, 8.40 ms since the frame before): input 0.00 ms; board 8.35 ms; layout 29.35 ms; draw 0.01 ms`
- **Nothing shows.** The detector draws nothing in the window (nexus shows no labels or hints).
- **Its own cost.** The frame-budget test measures a frame's markers (begin, 12 scopes, 3 phases added, end) on the
  real clock over 200,000 frames: about 0.6 to 0.7 µs a frame on the studio, under 0.01% of the budget. The test
  fails if it is over 1% (83 µs).

## The frame-budget test

`tests/window/test_frames.cpp`, CTest `window_frame_budget`, label `functional`: it uses real time, real shells
(`/bin/sh`) and the real link's thread over a stand-in ssh, and stays inside its working directory. It drives the
window's own code (`src/frame_host.h` `FrameHost`, the same frame start, rounds and events the app runs) with no
window: frames are laid out and played into a draw list, not presented. Its images are drawn from a texture cache
with the app's task pool configuration on Prax's memory device. Picture loaders open sources without touching
the cache. Studio alone requests realizations, so a device move drains the cache's own work before replacement. Each case runs in a window of its
own and reports every hitch with its frame and phases.

| Case | What it does |
| --- | --- |
| `first_frames` | the window comes up connected and draws its first frames |
| `typing_over_a_long_history` | typing into the prompt over 5,000 entries, the busy cursor breathing |
| `stalled_link_then_a_long_transcript` | the server goes quiet for seconds, comes back, and 4,000 entries arrive at once |
| `streaming_reply` | a reply streams a few hundred bytes a frame to 32 KB |
| `big_paste` | 1 MB pasted with Command-V (through the prompt's own paste), another tab the next frame, edits of the full prompt, typing at the limit, the prompt selected and typed over, 40 KB pasted and sent the next frame |
| `paste_a_screenshot_and_send` | a 5K screenshot's PNG from the clipboard: listed at once, loaded, its stamp's picture decoded and uploaded off the frame thread (`View::pictureLoads`), sent with Command-Enter, its upload answered, and the server's entry drawn with the image from the same picture (one load); the worst frame from the paste to its picture and from Enter to the sent bubble are printed |
| `paste_a_large_text_and_send` | 4 MB of text pasted (an attachment, read off the frame thread) and sent with Command-Enter, as above |
| `drop_a_large_file_and_send` | a 24 MB file dropped on the window, read from its path off the frame thread, and sent with Command-Enter, as above |
| `switching_tabs` | Command-digits between AIs with 3,000 entries each and the sprint tab |
| `broken_client_policy` | an applied client policy whose window rules fail, and four tabs chosen in one frame, four times: the window falls back to the packaged rules, made and compiled once off the frame (`stockClient`, `window_app.h`), never on a frame |
| `sprint_tab` | the board's page made, loaded and painted for the first time, polled, left and shown again |
| `terminals` | a command typed into a new tab before its shell has started, three Command-Ts, 10,000 lines of output, Command-W three times, a shell that cannot start |
| `text_scale` | Command-plus and minus over a long history and a terminal with 10,000 lines |
| `resizing` | a live resize, step by step, over a long history |
| `scrolling_up_a_long_history` | 5,000 entries scrolled up from the end a screen a frame and back, the estimated heights replaced by measured ones as items come into sight |
| `fallback_fonts` | emoji, CJK and Arabic text for the first time |
| `secret_dialog` | a secret request arrives over a long history and its dialog opens (docs/secrets.md); keys typed and taken back, a 222-byte token pasted (shown masked), Enter sends it in one action and the dialog closes; a second request cancelled with Escape |
| `slow_ssh_link` | the real link over an ssh that hangs for 3 s and fails |
| `long_reply` | a 5,000-line reply (headings, lists, prose, 400-line code blocks: eight 32 KB entries, as the server cuts it) arrives over 200 entries at the studio's size (2560 by 1440), is read from its end to its top a screen a frame and back, then Command-Up and Command-Down |
| `big_table` | a 2,000-row table (four 32 KB entries) arrives at the studio's size and is scrolled through a screen a frame |
| `find_in_a_long_transcript` | Command-F over 5,000 entries and the 5,000-line reply, a query typed a key a frame, five Enters, a reply streaming 60 frames with the bar open, Escape |
| `help_sheet` | `/help` over 3,000 entries at the studio's size, scrolled and closed |
| `model_and_account_pickers` | `/model` with a catalog and `/account` with 12 accounts, opened, stepped through and closed |
| `two_hundred_tabs_of_history` | 200 AIs with 300 entries each, Command-Right through all of them and back |
| `shown_after_replies` | three AIs with 3,000 entries each; while no frame is drawn (the window hidden) each gets 200 entries and a long reply; then frames, Command-Shift-C and tab switches |
| `long_markdown_draft` | a 6 KB markdown draft pasted into the prompt, then typing |

The preference files sit on a stand-in disk that takes 200 ms a write. Usage:
`nexus_frame_tests SLOW_SSH [--inject CASE FRAME] [CASE...]` (no case: all of them).

**A frame fails only if it is over the budget in every run.** A case with a frame over the budget runs again in a
fresh window, up to three runs in all. A real hitch is work on the frame thread, and it comes back on the same frame
each run; a frame the scheduler held up on a loaded host does not. The same frame is the same frame number when the
runs have as many frames, and otherwise (a case that waits on real time) the same place among the case's input events
with the same phase taking the most time. A failure names the frame, that phase, and each run's wall-clock time beside
the frame thread's CPU time (`CLOCK_THREAD_CPUTIME_ID`): CPU time near the wall time is work, far below it is waiting.
A frame that is not over again is reported as held up by the host. The budget stays 8.3 ms in every run.

**A window's first frame keeps half the budget, 4 ms.** Each case reports its first frame's work, CPU time and phases.
A first frame over 4 ms in every run fails the case, by the same three-run rule, so that a host doing the same work at
half the speed (every core busy) still keeps 8.3 ms. With the faces made before it (`warmShaper`) a first frame needs
0.2 to 1.1 ms on an unloaded studio; without, 4.3 to 5.5 ms, and the check failed in every run. The test's window also
opens as the app's does in its other step before the first frame (`main.cpp`): the client policy compiled and watched
(`policy::Host::watch`) and the window application decided once, so that a frame only evaluates the policy and adopts
a program its own thread compiled. Its first frame once compiled the whole client policy, which no frame of the app does
(the app moved it off the frame on 2026-11-21): 2.4 ms of a 3 ms first frame, growing with the policy (3 KB then, 59 KB
on 2026-11-30), until 5 to 11 of 17 cases failed it. Now a first frame needs 0.6 to 0.9 ms, and 1.6 to 2.2 ms over a
long history, most of it setting the text in sight for the first time. On macOS the
test's frames run at the QoS of an app's main thread (user-interactive), as the window's do; at the default QoS a loaded
host moves the thread to the efficiency cores, where the same work takes about twice the CPU time.

The proof that a real hitch still fails: `--inject` gives one frame 10 ms of busy work in the Keep phase.
`window_frame_budget_injected` (a case with a fixed frame count) and `window_frame_budget_injected_paced` (one that waits
on real time) pass only when the test reports that frame as a hitch in every run.

In CI the frame budget runs after the other functional tests, alone, under `nova-reserve run --exclusive` when every
slot on the host is free within 20 s, and shared otherwise.

The budget is kept by a Release build, as the app ships: the nightly's frame-budget job builds Release, and the Debug
jobs leave the test out. Unoptimised, every frame's work takes four to six times as long, evenly across the cases (on
the studio, 2026-12-02: `sign_in`'s first frame 2.18 ms in Release and 10 ms in Debug, `text_scale`'s 2.17 and 12 ms),
so a Debug run fails on its first frames and says it is a Debug build.

## What it found, and the fixes

Every hitch below failed the test before its fix.

| Hitch | Cause | Fix |
| --- | --- | --- |
| 400 ms on every case's first frames; 200 ms on Command-T, Command-W and a tab click | the terminal tabs and the selected tab written to disk on the frame | `StoreWriter` (`src/tab_order.h`): a writer thread takes the newest text of each file |
| 360 ms typing over 5,000 entries; 286 ms a long transcript arriving; 432 ms a tab switch; 25 ms each step of a resize | the whole history declared, shaped and laid out every frame | the transcript is virtualised (`src/view.h` `TranscriptItems`): only what is in sight and a screen either side is declared, each item keyed by its entry, the rest stood in for by spacers of measured or estimated height |
| frames at 8.3 to 8.6 ms while a reply streams | the open entry reshaped whole at each update | the open entry is laid out by paragraph, so only the last one changes |
| 95 to 106 ms each edit after a 1 MB paste | the prompt's text area lays out its whole text at each change | the prompt holds 32 KB, the server's text limit: Command-V reads the clipboard through the host, which cuts text past the room left (32 KB less the draft, plus the selection it replaces) and hands it on in one event, in its place among the events; the end of that tab's transcript says how much was left out ("1,015,808 of 1,048,576 bytes were left out: the prompt holds 32 KB."), brought into sight, until the draft changes |
| 5 to 17 ms on Command-T; the kill, join and wait on Command-W | the shell's fork and exec waited for on the frame, and its end | shells start and end on the terminals' thread; a tab shows at once and its shell appears in it; what is typed meanwhile is held and reaches the shell in order once its screen has the focus |
| a sysctl and a copy of the process arguments for every terminal every frame | the foreground process read for the tab's label each frame | read on the terminals' thread four times a second, and on the frame only when a title changes (one small call, the arguments only for a new process group) |
| 6 ms opening a terminal during a text scale change | (as Command-T) | (as Command-T); a new text scale reaches a terminal when it shows |
| 197 ms on the frame the board first painted; 8 to 12 ms of page tasks a frame | the board's page made, run and painted on the frame | the page runs on its own thread, as Prax's browser runs a tab (`src/board.h`) |
| 184 ms on the first emoji or CJK text | the font set finding and loading the fallback faces on the frame | `FontPrefetch` (`src/font_prefetch.h`) loads them on a thread at launch (98 to 122 ms remain: below) |
| 3.4 to 5.2 ms on every window's first frame (9 to 9.7 ms with every core busy) | the shaper making each text font's face (CoreText reading the font's tables) the first time it shapes with it: over half the frame, and nearly all of it with no history | `warmShaper` (`src/font_prefetch.h`): when the window opens, before its first frame, a line of Latin text is set in every text role of the window's theme over the Studio app's shaper, which keeps the faces; first frames are now 0.2 to 1.1 ms |
| 6 ms on the first frame over any history on the studio, 14 to 23 ms on x86 Linux (10 of 18 cases over 4 ms) | the replies' orphan check (`replyOrphanBreak`) shaping every greedy slice of a paragraph (each line's first words, again and again) to measure it | each piece of the paragraph is shaped once and a slice measures as the distance between its carets (`orphanCaretSpan` in `src/view.cpp`); first frames are 2.2 to 2.8 ms on the studio and on amd-1 (2.9 at most, every slot free) |
| a swap chain made twice at the first show | the overlay made at one size and resized to the screen as it showed | the window is given the screen's frame at launch, while hidden (not covered by the test: there is no window in it) |

Prax starts a terminal process in its first measured frame. The worker runs that frame at the tab’s measured size and pixel ratio before handing the terminal to the window. A Prax API to launch at a supplied view extent would remove the need for the worker’s temporary layout tree.

## The audit of 2026-12-02

After the hitch on paste (Glenn, 2026-12-02: "Are there any other places where we could hitch like that?"), every path
that can do slow work on the frame thread was looked at, and the ones that could be driven were driven in the test at
large sizes, in Release on amd-1 (x86 Linux, an idle bench), and the new cases again on the studio, which was under a
load average of 40 to 100 the whole time. Paste, send and attachment loading were fixed apart. Worst frame by case on
amd-1, wall time, before and after:

| Path | Before | After | Fix |
| --- | --- | --- | --- |
| a sent message's balanced bubble on any first frame (`help_sheet`, `shown_after_replies`, `model_and_account_pickers`, `long_markdown_draft` at 2560 by 1440) | 11 to 13.6 ms (frame 1) | 4.2 to 6.4 ms | `measureBalancedWidth` shaped the message again for every width it tried (up to 64): it now shapes it once (`PrTextShaping`) and breaks it at each width |
| `shown_after_replies`, frame 20 (a tab switch after replies arrived hidden) | 9.1 ms | within budget | the same, and the overscan budget below |
| `long_reply`, scrolling a 5,000-line reply | 8.6 to 20.3 ms on 7 frames (frames 1, 29, 69, 103, 124, 167, 207) | within budget | the overscan past the view is declared by a 4 KB budget, each item already in the tree free (`kOverscanBytes`, `declareItems`), not a whole screen of 32 KB entries; the orphan check keeps 4,096 paragraphs, not 512; a long entry is laid out by its pieces (below) |
| `big_table`, scrolling a 2,000-row table | 12.6 to 28 ms on 6 frames | within budget | the table's whole-word columns kept by their cells and width (`tableWholeWordColumns`); the overscan budget; a long entry by its pieces, a long table's pieces sized as the whole table (below) |
| find over 5,000 entries and the long reply | 30 ms (the first key), 13.5 and 17.7 ms (two more keys) | within budget | each entry from the server keeps its units, case folded, and its count of the query (`TranscriptFind`, by `Entry::origin`); the units are made 48 KB of entries a frame from when the bar opens, the newest first (`kFindUnitBytes`), and a key counts what is made; a match in a long entry brings only its piece into sight |
| 200 tabs of history, Command-Right and back | 7.95 ms | 7.95 ms | within budget |
| the help sheet, the model and account pickers, a long markdown draft (after the first frame) | within budget | within budget | |

Looked at and found off the frame or bounded: file writes (`StoreWriter`), shells and their ends (the terminals'
thread), the board's page (its own thread), fallback fonts (`FontPrefetch`), the client policy (compiled off the frame),
notifications and chirps (handed to the OS), the clipboard (through the host, cut to 32 KB), the dashboard (as the
board). The account menu and `/model` list are the pickers above.

**A window's first frame at 2560 by 1440 over a long history: 5.6 to 6.3 ms**, on amd-1 and on the studio, past the
first frame's 4 ms (kept at 1200 by 800 by every other case). It sets a whole screen of text for the first time, and
it scales with the screen. The app draws it while the window is still hidden at launch. The new cases draw their first
frame at the test's size, empty, and every frame after it at the studio's screen (`atTheStudiosSize`), each frame
keeping 8.3 ms; the 4 ms bar is unchanged.

**The ~60 ms frames in the owner's performance.jsonl of 2026-12-02.** Every frame after an idle of more than 1.5 s
(the window hidden, then shown with the hotkey) spends 28 to 52 ms in render, growing with the idle (17 ms after 1.3 s,
about 40 ms after 3 s or more); the first show after launch spent 98 ms in render and 43 in build. They are the reveal's
first frame: the window is shown at opacity 0 and an unpaced frame is asked for, about 2 ms later. Render is Prax's
(acquiring the drawable from the CAMetalLayer, preparing, encoding and presenting the frame), cold after the idle: a
Prax request (`docs/roadmap.sexp` prax-render-after-show). The build part of those frames, 18 to 22 ms after five
minutes hidden and 2 to 7 ms after short idles, is the layout of what arrived while hidden at 2560 by 1440;
`shown_after_replies` drives it, and is now within budget. The three frames of about 700 ms are paste, fixed apart.

## Known hitches: fixes outside nexus

Each is a case marked known in the test. Only the frames the case marks known (`Window::known`) may pass the budget,
each under the case's ceiling, the worst measured and about 15% (on the studio); every other frame of the case keeps
8.3 ms. `fallback_fonts` and
`big_paste` are Prax requests. On a heavily loaded machine (load average over 50) the measured frames run up to
several times longer; a known frame past its ceiling fails only if it is past it in every run, as above.

- **`fallback_fonts`, 60 to 124 ms on the first frame that sets such text, ceiling 145 ms.** Each text font of the window's kit matches the font set's
  fallback faces itself the first time a cluster needs one (Prax `text_font.cpp` `matchFallback`), on the thread that
  lays the text out, and a kit makes its own text fonts (`kit.cpp` `makeFonts`). Warming the window's kit before its
  first frame takes the same time on the main thread, and warming another kit or the same shaper on a thread does not
  help. The request: a way to match a text font's fallback faces ahead of need, or off the frame thread, or text fonts
  that share their matched order.
- **`big_paste`, 10.5 to 13 ms, ceiling 15 ms**, on each frame that sets 32 KB in the prompt: the paste, each edit of
  a full prompt, and a full prompt's tab shown again. The kit's text area shapes and lays out its whole text at each
  change, about 0.35 ms a KB on the studio. The request: a text area that reshapes only the paragraphs an edit changed.
## Long entries

The server cuts a long reply into entries of 32 KB, and an entry was one item of the transcript, shaped and laid out
whole on the frame it came into sight: 11 to 25 ms on amd-1, 60 ms of CPU for a 32 KB table on the studio. Shaping
and breaking 32 KB of text alone takes about 10 ms. Now an AI entry past 6 KB (`kPieceEntryBytes`) is laid out by its
pieces of about 2 KB (`kPieceBytes`, `EntryPiece` in `src/view.h`), each an item of the transcript, so that a frame
sets only the pieces in sight and its overscan. The entry stands as one item, with an estimated height, until it first
comes into the items a round takes in; then it is cut (`cutItem`): its Markdown parsed once, and cut between
paragraphs where neither is a quote or an image and the whole entry would put a paragraph's gap between them (never
under a heading, nor between a paragraph and the list it leads into, which stand closer: `chatGapAbove`), and a paragraph longer than a piece inside itself: a code block at a
line feed, a table between rows, prose (not a list item or a quote) after a space. A piece after the first stands
below the one above it as its paragraphs, list items, lines and rows do (`gapAbove`: a paragraph's gap, a list's, or
none), not an entry's. A long table's pieces each hold two rows of no height, unseen, of each column's widest cell and
longest word (`tableSizing`: the few cells and words with the most bytes in each column are measured), so that every
piece takes the columns the whole table would.

`window_functional_long_entries` lays out a long reply of paragraphs, lists and headings, one with a 300-line code
block, and a 300-row table, by its pieces and whole (`View::wholeEntries`), and checks that every word stands in the
same place (within half a pixel); it fails with a piece's gap off by a pixel or with the sizing rows left out.

One look changes, by design: a single paragraph longer than a piece (2 KB of prose with no blank line, which an AI does
not write, but which the server's 32 KB cut makes of a table's or a code block's lines once its header or fence is in
the entry before) ends a line where it is cut, about every 2 KB. Where its lines break otherwise depends on the whole
paragraph's shaping, about 10 ms for 32 KB, which is the work the pieces leave out.

Worst frame on amd-1 (Release, the bench shared, three runs each), before and after, wall time and the frame thread's
CPU time:

| Case | Before | After |
| --- | --- | --- |
| `long_reply` | 23.1 ms (cpu 23.1), known | 4.1 ms of CPU on any scroll frame; the worst frame the first at the studio's size (frame 2, cpu 5.6 ms) |
| `big_table` | 30.2 ms (cpu 30.2), known | 5.7 ms of CPU (frame 2, as above) |
| `find_in_a_long_transcript` | 61.2 ms (cpu 38.9) on the first key, 14.7 ms on a later key, known | the first key under 1 ms; the worst a key whose match is in the history above the reply, a jump to a new screen (frame 16, cpu 6.5 to 7.2 ms on the shared bench) |

## Preferences on a kill

The tab order, the terminal tabs, the selected tab and the text scale are written by the writer thread (`StoreWriter`), never on the
frame. A kill of the app (not a quit, which writes what is waiting) loses at most the one write waiting after the last
change: the files then hold the state from before it. Accepted for the frame budget.
