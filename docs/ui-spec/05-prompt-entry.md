# 5. The prompt: entry, bubbles, keys and queue

The prompt, its queue, its bubbles and their balance are the feel of the application, and are specified exactly (R042).
The words held, sending, sent and unread, sent and read, the nudge and full send are the glossary's. Values are vanilla;
a fork or a person may change any of them. Lengths are in points at k = 1 and scale with k.

This part owns `prompt_style.*`, the prompt's `ui_style` and `ui_keys` keys, the held bubble's `pending_*` values,
`hold_on_enter`, `take_queue.join` and the balance of a person's bubble. Others are named by reference: bubble shape
(04), the scanner (06), the tray (07), motion (08), sound values (09), commands (10), words (02), editing (11).

## 5.1 What it feels like

- **Instant.** Every key press is answered on the press. Its sound plays before the work it starts, never on the
  server's reply, and the frame that handles the press draws its result: the held or sending bubble, the emptied
  prompt, the AI shown at work (R022).
- **Never waiting.** No key waits on the server, a file or a decode (R024). A large paste becomes an attachment that
  loads while you type past it (R069). A held key acts once: holding Enter never sends twice.
- **Nothing lost.** A draft and a held bubble are yours. Only your send or Command-Delete clears them, and they survive
  a quit, a crash, a kill, a reinstall and `/restart` (R060). A send the link cut comes back into the held bubble.
- **Calm.** Nothing stands under or around the prompt but its box: no label, hint or placeholder (R062). What moves is
  slow: the caret breathes and the held bubble's dashes march (5.4, 5.5).
- **The eye rests in one place.** The prompt is pinned to the window's foot, and with one line the caret always stands
  in the same spot. What you hold or send appears just above it, at the right of the conversation panel's foot, with the
  AI's state cell on the same row at the left. The bubbles grow upward from there; the prompt does not move.

## 5.2 Layout and balance

### The column

An AI tab holds, top to bottom: the tab strip (03), the conversation panel (04) and the footer. The footer holds the
attachment tray (07, only while attachments wait), the phone's voice trouble line, and the prompt box, with
`ui_style.footer_padding` above and below. The panel and the prompt box are both `prompt_style.width` percent of the
window, centred, so they share their left and right edges. The dashboard and terminal tabs have no prompt.

### The edges and the two insets

- **The left edge.** The panel's left padding is `ui_style.prompt_border_width + prompt_style.padding_x` (23.4). The
  prompt's text, the caret, the AI's text and the state cell all start on this one edge (R078).
- **The caret's room below.** Build this: the caret's room below is `(prompt height - caret_height)/2 - caret_offset_y`
  times k, 24.6 points shipped; the panel's bottom padding, the person bubble's right inset and the pinned state row's
  bottom all use it. A person's entry is pushed right by `room below - ui_style.bubble_padding_x`, so a bubble stands
  as far from the panel's side and foot as the caret from the prompt's foot. The room is also taken off the column a
  person's bubble is measured in (5.6).
- **The caret's room above**, `(prompt height - caret_height)/2 + caret_offset_y` (28.6), is only the state row's gap
  under the last text (06).
- The panel's top and right padding are `ui_style.bubble_padding_y` and `bubble_padding_x`.

```
  |<-23.4->|                                                  |<-24.6->|
  .--------------------------------------------------------------------.  conversation panel
  |        AI reply text, wrapping at two thirds of the column ...     |
  |        #                                 .---------------------.   |  state cell left,
  |        ^ cell bottom = bubble bottom     | your last message   |   |  your bubble right
  |                                          '---------------------'   |
  |                                                          24.6 v    |
  '--------------------------------------------------------------------'
  .--------------------------------------------------------------------.  prompt box, 81.2 tall
  |        #|                                                          |  caret, 24.6 above the foot
  '--------------------------------------------------------------------'
```

### How the layout keeps its weight

- While anything of yours waits at the foot (held, sending, or sent and unread), or your message is the last entry,
  the state cell's row leaves the flow and sits pinned beside those person bubbles **only** when nothing draws after the
  transcript (`!afterTranscript`, 04, 06); whenever a growing AI reply, "Compacting…", a problem line, sign-in feedback,
  a cut line, or the out-of-credits bubble stands after the transcript, the bar stays in its own flow row below them
  and person bubbles render above it.
- The bar is capped at `2/3` (`66.666667%`, `ui_style.scanner_share_percent`, matching AI reply width `reply_width` /
  `bubble_max_percent` and never wrapping) of its row width; whenever active agent cells exceed what fits inside that
  `2/3` cap (reserving room for the badge), lamps are clipped to stay within `2/3` and the clipped `+N` count renders in
  a little grey `CaptionBubble` pill to the right (R245, R246, refining R092/R093). While `!afterTranscript` and the
  strip (lamps plus any `+N` pill) fits alongside right-aligned person bubbles (`<= 100 - person_bubble_max_percent`,
  i.e. `50%` on desktop), person bubbles share the bar's row; once the strip widens past `50%` (into `50%..66.67%`) or
  `afterTranscript` holds, trailing/pending person bubbles take the line above the bar so nothing ever overlaps (R076,
  R246).
- The bubbles at the foot stand, top to bottom: sent and unread (oldest first), then sending, then the held bubble,
  always lowest, nearest the prompt (fixed). Each is its own entry, `ui_style.entry_gap` apart.
- Enter or Command-Enter with a draft or a held bubble jumps the transcript to its end on that press, with no glide
  (fixed). Shift-Enter does not move it.
- The prompt grows upward from its pinned foot; the panel above shrinks by the same amount. When the draft is sent the
  prompt drops back to one line and the panel grows down again; the caret returns to its one-line place.

### Widths on each form

Widths are percentages, so the layout scales with the window; nexus sets no minimum window size.

| form | prompt and panel width | person bubble cap |
|---|---|---|
| desktop | `prompt_style.width` | `ui_style.person_bubble_max_percent` (04; at most half, R073) |
| tablet (idiom `pad`) | the window less `ui_style.tablet_edge` each side: `100 × (W - 2 × edge) / W` when `W > 2 × edge` (fixed formula, R016) | the full width with `ui_flags.mobile_full_width_replies` |
| phone | `prompt_style.width` | the full width, as above |

On a phone the prompt takes no focus by itself (`focus_prompt` off); a tap brings up the software keyboard, and the
window is laid out above it. An attached hardware keyboard is the input (R017). The phone's prompt box holds a
microphone button at its right end, `prompt_style.gap` from the text, that dictates into the draft. It has no key
(R210, R211; 10.10). In a narrow window text wraps sooner, the balance picks a width no narrower than half the cap, and the prompt
reaches its line limit sooner.

### Each state, sketched

`#` is the caret or the state cell, `= =#= =` the bar, `[ ]` a sent bubble, `[: :]` the held bubble. Not to scale.

```
 empty, idle                                  typing three lines (the box grows up; its foot stays)
 |  The AI's last reply ...            |      |  #                                  |
 |  #                  (grey cell)     |      '-------------------------------------'
 '-------------------------------------'      .-------------------------------------.
 .-------------------------------------.      |  First line of what I am writing,   |
 |  #                                  |      |  which wraps and goes on, with a    |
 '-------------------------------------'      |  **bold** word, third line#         |

 held, AI idle                                sending (just pressed; at work from the press)
 |  The AI's last reply ...            |      |  The AI's last reply ...            |
 |  #           [: look at this  :]    |      |  = = #= = =       [ look at this ]  |
 '-------------------------------------'      '-------------------------------------'

 working: two sent and unread, one held       a bar past half the row (R076)
 |  ... the AI keeps working           |      |                   [ my message ]    |
 |               [ first, unread  ]    |      |  = = = = = = = = = #= = = = =       |
 |               [ second, unread ]    |      '-------------------------------------'
 |  = = #= = =   [: held line one :]   |
 |               [: held line two :]   |      refused (no session yet; the draft stays)
 '-------------------------------------'      |  [ No session with ada yet. ]        |
                                              |  #                                  |
 narrow window (all widths shrink)            '-------------------------------------'
 |  Reply wraps sooner ...  |                 .-------------------------------------.
 |  #       [ two even  ]   |                 |  look at this#                      |
 |          [ lines     ]   |
```

## 5.3 The prompt box

A rounded box with a `ui_style.prompt_border_width` border, fill `prompt_style.fill`, border `prompt_style.border`,
all four corners `prompt_style.radius`. It holds the text area and, on a phone, the microphone, `prompt_style.gap`
apart and bottom-aligned. It shows on every AI tab while its prompt is open. Before the window has reached its server,
one plain line giving the link's state stands in its place (08).

The text area inside is frameless: the toolkit's own frame, border and left padding are taken off, so the rounded box
is the only frame (11.9 gives what remains: 4 above and below, 6 at the right, invisible borders).

**Size.** With one line the box is `prompt_style.height` tall (81.2). The space above and below the text area is
`promptPadY = max(0, (height × k - oneLineArea)/2 - 1)` (14.72 at k = 1, fixed), where
`oneLineArea = line_pitch × k + 2 × 4 + 2` is the text area's height for one line (49.76 at k = 1, fixed). The left
and right padding are `prompt_style.padding_x`. Note: in v1.0.35 `ui_style.prompt_border_width` is applied unscaled
and `promptCaret` subtracts literal `1` vertically instead of `prompt_border_width` (`src/view.cpp:6335`; Build this:
use `prompt_border_width`).

**Lines.** The text wraps at the area's width, breaking inside a word that fits no line. The box grows by one
`ui_style.line_pitch` per line up to `prompt_style.max_lines`; past that the text scrolls inside the area and the box
stays at its largest (eight lines: 359.52). The row count is the text's height at the last layout. While the prompt
holds a rendered quote, the area is exactly as tall as its text (`quoteAreaHeight`), within the same limit (a quote
inserted by double-click or paste expands one frame later).

**Limit.** The draft holds at most 32 KiB (fixed, the server's own limit). Typed or pasted text past it is cut, and
one line at the transcript's end says how much (`ui_text.cut_prompt`). Holding text whose joined held bubble would
pass the limit is refused with `ui_text.combined_message_limit`.

**Focus.** On a desktop or tablet the prompt takes the focus every frame unless a picker, modal, tab session menu,
touch account menu, compact phone menu, help sheet, secret or account/server dialog, Disconnected card
(`disconnectedHolds`), the find bar, a desktop transcript selection (`view.promptDismissed`), or a touch tap that ended
editing holds it (fixed; R248). While any tab menu, compact phone menu, picker, dialog, or modal popup is open on the
active tab, the prompt is inactive: zero caret and zero selection highlight are drawn in the prompt window, and
dismissing the menu or popup on the same tab restores focus, caret, and prior selection without losing the draft (R248).
So typing anywhere in an AI tab types into the prompt, and Tab from it has no lasting effect (11.3). While the
Disconnected card stands (07), the prompt has no focus and no caret.

| key | value |
|---|---|
| `prompt_style.width` | 98 (percent of the window) |
| `prompt_style.fill`, `border`, `ink` | `#272728`, `#3a3a3a`, `#f3f3f3` |
| `prompt_style.radius`, `gap` | 20.16, 20.16 |
| `prompt_style.height`, `padding_x` | 81.2 (2.9 × 28), 22.4 |
| `prompt_style.max_lines` | 8 |
| `prompt_style.bold` | false (true draws the draft in the Strong role) |
| `prompt_style.text_peak` | 1.8 (on an HDR display the draft's ink is drawn at `clamp(headroom, 1, text_peak)`) |
| `ui_style.prompt_border_width` | 1 |

## 5.4 Typing

### Editing

Editing inside the box is the toolkit's text area: keys in 11.1, pointer, input method and clipboard in 11.2. The prompt
has no undo or redo: Command-Z and Command-Shift-Z do nothing (11.1). Shift-Enter puts a line feed at the caret (fixed).
While an input method composes, Enter and Escape are the input method's.

### Markdown as it is typed

The draft is drawn in the Body role (Strong with `prompt_style.bold`), in `prompt_style.ink`. Basic Markdown renders
as it is typed, with the sent bubble's parse (R063), in seven faces (fixed): text; quote (04's quote look, regular
weight, muted ink); emphasis `*x*` or `_x_` (italic at the prompt's weight); strong `**x**` (bold); strong emphasis
(bold italic); inline code (mono on `transcript_style.code_fill`, corners `code_radius`, 04); and hidden markers. A
face shows from the frame its closing marker is typed, with nothing else on the line moving; the window lays out
once more in that frame (`promptRestyleRound`, skipped during IME composition) so no frame shows the old faces. Only
the first 64 spans (`kPromptStyledSpans = 64`) take faces (fixed); later ones show
as typed, their markers dimmed and code on a plain highlight. Headings, lists, code blocks, rules and tables are not
drawn in the prompt; their markers show dimmed. A heading (a `#` line, or a line over a line of `=` or `-`) is plain
text at the prompt's size and weight, and the sent bubble draws it the same way (R226; 4.3.2). A link shows in the link ink (04) with its source in sight. With
`transcript_style.markdown` off only quotes are styled.

**Markers.** A finished span's markers stay characters of the draft: the caret, a selection, a copy and the bytes sent
step over each one. Out of sight they are set at 0.01 points, with no line height and no ink (fixed). They come back,
at `ui_style.prompt_markup_opacity` of the prompt's ink, while the prompt has the focus and the caret is in the span or
on either edge, or a selection overlaps it. The one exception (fixed): the caret on the edge because the person just
typed the closing marker leaves them hidden until it moves. Markers hide only where the bubble's parse makes a span:
`snake_case_name` and `*.cpp and *.h` keep every character; `2*3*4` draws the 3 italic.

| key | value |
|---|---|
| `ui_style.prompt_markup_opacity` | 0.5 |

### The caret

**Look.** A rounded orange block, `caret_height` tall and `caret_height × caret_aspect` wide, corners `caret_radius`,
drawn as one lamp of the scanner, with the lamp's whiter core and glow (06), in `prompt_style.caret_ink` (R077). It is
the size and shape of the state cell and stands on the same left edge (R078).

**Place.** Centred on its line, moved down `caret_offset_y`, kept inside the field. At the end of the text (no line
feed last) it stands `caret_gap` after the last character. Inside the text it is thin:
`max(insertion_caret_min_width, insertion_caret_width × k)`, rounded to whole device pixels, centred on the insertion
point (fixed rule). At the end of a hidden closing marker it takes its line's top and bottom from the last visible text.
It shows only while the prompt has the focus, nothing is selected, and the prompt is active—no tab menu, compact phone
menu, picker, dialog, or modal popup is open on the tab (R248).

**Light.** The caret pulses in every state of the AI, idle included, half a cycle out of phase with the one-pip pulse
(`PipPulse::opposite`, fixed phase, R077). While the AI works, the caret runs on the pip's clock, so when the pip is
bright the caret is dim. While idle before any work on that session, the clock runs from process `t = 0` (`view.time`);
after work, it runs from the AI's last start of work (or from the restart after its last nudge). With animation off it is held fully lit. So its cycle, curve, floor and HDR peak are the scanner's
(`transcript_style.scanner_seconds` 1.5 s and the rest, 06), and it never blinks off. A nudge moves the clock's origin,
so the caret's phase jumps at the press; it does not go dark with the bar. Animation is off with
`transcript_style.idle_animations` off, with Reduce Motion, or under the battery rule (08).

| key | value |
|---|---|
| `prompt_style.caret_ink` | `#ff801f` |
| `prompt_style.caret_height` | 28 (clamped in v1.0.35 against fixed 28 rather than `ui_style.body_size`; Build this: validate against live `ui_style.body_size`) |
| `prompt_style.caret_aspect`, `caret_radius` | 0.618034, 3.36 |
| `prompt_style.caret_offset_y`, `caret_gap` | 2, 2 |
| `ui_style.insertion_caret_width`, `insertion_caret_min_width` | 2.5, 2 |

### The prompt pulse

The `caret_*` timing keys do not time the caret. They drive the **prompt pulse**, used only by the prompt's selection
and the "Connecting" line (08). With no `caret_curve` given, the client policy builds one: holds of `caret_hold` (lit)
and `caret_bottom_hold` (low), each capped by Starlark at 0.45 of the cycle (note: in v1.0.35 C++ `readSurface` clamps
`caret_hold` at 0.35 s and does not read/validate `caret_bottom_hold`; Build this: align C++ validation with Starlark); a rise of `(1 - holds) / (1 + caret_fall_ratio)`
of the cycle and a fall `caret_fall_ratio` times that (shipped: rise 0.533 s, lit 0.1, fall 1.067, low 0.1). The gain
is `round(64 × (caret_floor + (peak - caret_floor) × (0.5 + amplitude × (wave - 0.5)))) / 64`: `wave` is the curve at
`time mod caret_seconds` (1 with animation off), `peak = clamp(headroom, 1, caret_peak)`, `amplitude` 1 for Connecting
and `selection_pulse_amplitude` for the selection.

| key | value |
|---|---|
| `prompt_style.caret_seconds`, `caret_hold`, `caret_bottom_hold` | 1.8, 0.1, 0.1 |
| `prompt_style.caret_fall_ratio`, `caret_peak` | 2, 3 |
| `prompt_style.caret_curve` | built: `[[0,0],[0.296296,1],[0.351852,1],[0.944444,0],[1,0]]` |
| `prompt_style.caret_motion` | `"ease"` (or `"linear"`) |
| `ui_style.caret_floor` | 0.48 |

### Selection

A selection in the prompt is filled with `caret_ink` at the prompt pulse's gain, moving `selection_pulse_amplitude`
of its range around its middle, at `selection_opacity`. Build this: the selection fill, and the plain code highlight
past the 64th span, have rounded corners like every shape nexus draws (R020), `message_card.selected_radius` × k.
`prompt_style.selection` is the transcript's selection colour, not the prompt's. Command-Shift-Left and
Command-Shift-Right select to the start or end of the whole draft, across lines. Shift with the arrows and the word
keys extend a selection as 11.1 says. A selection holds a quote whole or not at all. While any tab menu, compact phone menu, picker, dialog, or modal popup
is open on the tab, the prompt's selection highlight is suppressed (`PrColor{}` and leaf highlights cleared) and comes
back intact when the menu or popup closes on that tab (R248).

| key | value |
|---|---|
| `ui_style.selection_opacity` | 0.42 |
| `ui_style.selection_pulse_amplitude` | 0.25 |
| `prompt_style.selection` | `#3d5a80` |
| `prompt_selection_shortcuts` | `Command+Shift+ArrowLeft`: start, `Command+Shift+ArrowRight`: end |

### Quotes in the prompt

A double-click or double tap on a transcript block appends it to the draft as `> ` lines and two line feeds, the caret
at the end (R064, R065; gesture in 04). Pasted and dropped text goes in by the same path (R218; below). The prompt draws it rendered: a bar on the caret's left edge, the text after it
in the muted ink, one quote gap above and below (R067, R068), one unit the caret steps over and Backspace or Delete
removes whole (R066). A copy or cut of a selection holding a quote gives the draft's `> ` Markdown.

**Build this (quoting a transcript image, R237, #1098; v1 PR #1298 `89992205`):** Double-clicking a displayed reply image in the transcript (4.4.8) — or double-tapping it on touch (`ui_flags.image_quote`) — **attaches** the image's original file bytes (as the server read them, never the display copy) to the current draft the same way a paste does (not a `> ` text line). Draft text and the system clipboard are untouched, the prompt takes focus, and the transcript does not move; on send (`Enter` or `Command-Enter`), the recipient receives the image itself alongside the draft's text. (Known platform gap: iOS cannot attach files yet.)

### Paste and attachments

Paste (`ui_keys.paste`) reads the clipboard off the frame thread. Text from anywhere (the transcript, the prompt
itself, another app) and text dragged and dropped on `Panel::Prompt` (active only while no server picker is asking)
take the same path; files dropped become attachments:

- text of 4096 bytes or more becomes an attachment named `pasted.txt` (fixed), or, past the 32 MiB attachment limit
  (fixed), is refused with one problem line; this check comes first;
- with `ui_flags.paste_link_plain` on (shipped true, `#1048`), a trimmed single-line `http://`, `https://` or `www.`
  link (no internal `\r` or `\n`, parsed as one link spanning the entire trimmed text) goes in plain at the caret,
  stripped of surrounding whitespace;
- other text, in an AI tab, goes in as a double-click quote does, by the same path (R218): every line becomes a `> `
  line, with a blank line before the quote when text comes before it and two line feeds after, the caret under the
  quote, cut to the room left as a quote is. It goes in at the caret (a double-click quote appends at the draft's end;
  with the caret at the end the two give the same draft and caret). It plays no sound, as a double-click quote plays
  none;
- text that is already a quote (its first line, past any leading line feeds, starts with `>`, such as a cut of the
  prompt's own quote) and a blank paste go in as they came, at the caret, cut to the room left;
- a clipboard image or file, or a file dropped on the window, becomes an attachment, unchanged by R218.

Other text fields (the find bar, dialog and card fields) take a paste as typed. With `ui_flags.paste_as_quote` off,
text pastes as typed into the prompt too.

An attachment shows at once, loading, in the tray above the prompt (07). Its read and checks run off the frame thread,
and its end turns it ready or failed without touching the draft or the caret (R069, R070). Enter and Command-Enter send
the ready ones, each a line naming its file ahead of the text; a loading or failed one stays for the next message. A
pasted image is its own bubble, nothing behind it, rounded (R021). `ui_keys.remove_attachment` with the caret at the
draft's start and nothing selected removes the newest attachment (fixed condition); Command-Delete removes them all. A
click on an attachment does nothing (R072).

| key | value |
|---|---|
| `ui_keys.paste` | `Command+V` (Control+V on a PC with mac mode off) |
| `ui_keys.remove_attachment` | `Backspace` |
| `ui_flags.paste_as_quote` | true (false pastes text as typed) |
| `ui_flags.paste_link_plain` | true (trimmed single-line URL pastes plain at the caret) |

### Drafts are kept

- Each session keeps its own draft (R141) and its own held, sending and sent and unread bubbles (R216). The prompt
  field is the separate prompt window: showing another session puts the old draft aside and brings the new one's back
  into the same field. The bubbles above the prompt belong to the session: a person can hold lines in one session,
  switch to another and hold lines there, switch back and forth, and each session's queue stays in it (0.2.17).
  Coming back to a tab puts the caret at the draft's end.
- Build this: every session's draft and every held bubble are kept on disk by session and come back after a quit, a
  crash, a kill, a reinstall or `/restart`; only the person's send or Command-Delete clears them (R060, R216). They
  are written off the frame thread whenever they change (in v1.0.35, `composers.txt` keys by `(server, AI name)` and
  therefore saves only the active session's draft and held bubble per AI tab).
- A kept draft that meets a draft already there is put before it, joined by a blank line (fixed).
- The draft of an AI that is removed is kept and given back when an AI of that name returns (R027).

## 5.5 The bubbles above the prompt

Every person's bubble has one shape: fill `transcript_style.fill`, corners `transcript_style.radius`, padding
`ui_style.bubble_padding_y` and `bubble_padding_x`, at most `ui_style.person_bubble_max_percent` of the column,
right-aligned, in the person's ink and weight (04). Images stand above the text, each its own bubble. There are exactly
two looks, held and sent (R057).

### The held bubble

**When.** From the first Enter on text until a send or Command-Delete. Only in its own session: a tab showing another
session shows that session's held bubble, and this one waits for its return (R216, R224).

**Look.** A dashed outline drawn inside the bubble's edge: `pending_outline_width` (`width = pending_outline_width × k`)
wide, in `prompt_style.caret_ink` at full light (not pulsing), stroked along the inset centerline box
(`inset = width / 2`, `w = width_bx - width`, `h = height_bx - width`) with clamped corner radius
`r = clamp(transcript_style.radius × k - inset, 0, 0.5 × min(w, h))` (R031). Nominal dash and gap lengths are
`dash_0 = pending_dash_length × width` and `gap_0 = pending_dash_gap × width` (`L_0 = dash_0 + gap_0`, default `3` and
`2` stroke widths: 9 and 6 points). Because `prPathAddCornerRect` begins and closes the contour at `(left + r, top)`,
each held bubble snaps an integer pattern count `N = max(1, round(P / L_0))` to its exact centerline rounded-rectangle
perimeter `P = 2(w + h) - (8 - 2π)r`, giving `period = P / N`, `dash = period × (dash_0 / L_0)`, and
`gap = period - dash` so the `pending_dash_length : pending_dash_gap` ratio holds and no fractional stub dash or pinch
gap forms at `(left + r, top)` (`pending_dash_length <= 0` or `w <= 0` or `h <= 0` draws nothing; `pending_dash_gap <= 0`
or `L_0 <= 0` falls back cleanly to a solid continuous outline). Each Enter on text adds the draft,
separated from earlier held text by a blank line (two line feeds, `kHeldJoin`).
It is balanced as a sent bubble is (5.6).

**Motion.** Both stop when animation is off.

- The dashes march clockwise (11.9): one snapped pattern `period = P / N` every `pending_dash_seconds`, in 64 linear steps
  (`dashOffset = -period × step / 64` for `step` in `0..63`, fixed). The outline painter's cache `revision` mixes
  `caret_ink`, `pendingDashStep`, scaled `pending_outline_width` and `radius`, and both `pending_dash_length` and
  `pending_dash_gap`.
- The text breathes: its ink gain is `1 - pending_text_pulse × (0.5 - 0.5 cos(2π t / pending_text_seconds))`, a raised
  cosine from full to 90% and back (fixed shape).

| key | value |
|---|---|
| `transcript_style.pending_outline_width` | 3 (0 draws none) |
| `ui_style.pending_dash_length`, `pending_dash_gap` | 3, 2 (stroke widths) |
| `transcript_style.pending_dash_seconds` | 2 (0 stops the march) |
| `transcript_style.pending_text_pulse`, `pending_text_seconds` | 0.10, 2.8 |

### Sending

**When.** From the press that sends until the server's state holds the message. A message with attachments shows
sending, its images at its top from the first frame, while the upload runs (messages with `sentPictures` skip
bubble width balancing). A server command (`/model`, `/effort` and
the like, but not `/goal <text>`) shows no sending bubble. A sending bubble belongs to the session it was sent to
and shows only while its tab shows that session; on Command-N's page it takes the new session once sent (R216).

**Look.** The sent look: no outline, no motion. While it shows over the server's idle, the AI shows at work from the
press, and nothing pressed ever shows grey ahead of the server (06).

**A new session.** Command-N's new session shows its page at once, empty and typable, with the AI shown at work.
Once the server makes the session, `ui_text.session_new_prompt` (`"Let's begin"`) is sent to the AI marked hidden
(`{hidden: true}`, `Action::opening`): it is never drawn as a sending bubble or transcript entry and is never restored
to `held` if creation fails (`settled.dropped`). Only text or attachments the person entered before the session exists
show as sending bubbles and return to the held bubble with a problem line if making fails (R145, R147).

### Sent and unread

While the AI works, what was sent waits on the server, unread. The window mirrors the server's queue and draws each
message in it as a sent bubble, oldest first, above any sending and held bubble. It has no look of its own (R057). At
the turn's end the server gives the next one as a new turn; on a nudge it takes them all into the running turn (5.8).
Either way the bubble leaves the foot and the message stands in the transcript where it was taken in, below all the
AI's text shown then (R059).

### Sent and read

The person's entry in the transcript (04). Its arrival plays no second cue: the press already played it. The person
flash brightens a just-sent message's text (08); with the shipped `person_flash_peak` of 1 nothing is drawn, as a flash
is added only above 1 (fixed).

### Refused

There is no refused bubble. A send the window refuses itself (no session yet, a model limit with no choice on its way,
an upload running, a sign-in that takes Enter, an over-long prompt) plays no cue, leaves the draft and the held bubble
as they were, and says why in one caption line at the transcript's end (04, words in 02), gone at the person's next key.
A send the server refuses comes back as the server's answer in the transcript. A send the link cut, or an upload that
failed, puts its text back at the top of its own session's held bubble (shown, or kept for the session's return),
joined by a blank line (`kHeldJoin`), and its attachments back above the prompt.

## 5.6 Balancing a person's bubble

A person's bubble does not fill to its cap. It takes the one width that balances all its lines, so no line is left
with a word alone (R074, R075). This holds for held, sending, sent and unread, and sent bubbles alike. Every number
below is fixed.

1. The **cap** is the bubble's widest text: the entry's width (the column less the caret's room below) times
   `person_bubble_max_percent`, less the padding both sides.
2. Each paragraph is measured as the bubble draws it: without its Markdown marks, in its face, in the room its indent
   leaves (a quote's bar and gap, a list's gutter). A code block, table or image, or a word wider than the cap, keeps
   the cap.
3. If no paragraph wraps at the cap, the cap stays.
4. Widths are tried from the cap down, each 0.5 points under the widest line of the last wrap, down to the larger of
   half the cap or the widest word, at most 128 tries. A paragraph that takes five lines or more at the cap is **long**;
   if any is long, each step is also at least a hundredth of the span from the cap to the narrowest.
5. A width's cost: for every line of every paragraph that wraps, the room it leaves as a share of that wrap's widest
   line, squared, the paragraph's last line counting three times. A long paragraph counts only its last line, and only
   its room past two fifths. A one-line paragraph costs nothing. The cheapest wins; a tie goes to the wider.
6. The bubble's width becomes that wrap's widest line rounded up plus one point, never past the width it was broken at,
   plus the padding. Within half a point of the cap, the cap stays.

Results are kept per text, face and room (the store is emptied at 512), so drawing a bubble again lays out no text.
(Build this: measure each inline bold, italic, code and heading run in its true face and include `markdown`,
`person_headings`, `list_column_em` and `list_gap_em` in the cache key; in v1.0.35 `measureBalancedWidth` flattens runs
into one plain font and `updateLook` omits clearing `view.balancedWidths`.)

## 5.7 Keys in the prompt

### The LOCKED table (R043)

The prompting and sending table is locked: only the owner changes it (R043, R044). Its cells are reproduced in its
own words; "Queued bubble" is the held bubble, and "something sent and unread" is the server's queue. The owner's
quoted reasons inside three cells are left out here (R054, R055, R056).

| Prompt | Queued bubble | AI | Key | What happens | Sound and effect, on the press |
|---|---|---|---|---|---|
| text | any | any | Enter | the text joins the queued bubble (it queues) | hold sound |
| empty | yes | any | Enter | the queued bubble is sent | send sound |
| empty | no | working, something sent and unread | Enter | THE NUDGE: the real interrupt; the AI reads what was sent | nudge sound + knight rider; no send sound |
| empty | no | working, nothing sent and unread | Enter | cosmetic nudge, nothing sent, nothing stopped | nudge sound + knight rider |
| empty | no | idle | Enter | cosmetic nudge, nothing sent | nudge sound + knight rider |
| any | yes | working | Command-Enter | THE FULL SEND: the queued bubble (and any draft, last) is sent and the AI is interrupted to read it, one press | nudge sound + knight rider; no send sound |
| any | yes | idle | Command-Enter | THE FULL SEND, cosmetic: the queued bubble (and any draft) is sent; nothing to interrupt | nudge sound + knight rider; no send sound |
| text | no (and nothing sent and unread) | any | Command-Enter | sent normally: no full send, no interrupt | send sound |
| text | no (with sent and unread) | any | Command-Enter | THE FULL SEND (`#1063`): draft is sent and the AI is woken/interrupted to read the queue and draft together | nudge sound + knight rider; no send sound |
| empty | no (with sent and unread) | any | Command-Enter | THE NUDGE / WAKE (`#1063`): `take_queue` fires even if idle (or via `wakeOnSend` once an upload/create lands) | nudge sound + knight rider |
| empty | no (nothing sent and unread) | any | Command-Enter | cosmetic nudge, never a take or an interrupt | nudge sound + knight rider |
| any | any | working | Command-Shift-Enter | THE FORCE FULL SEND: the prompt (and any queued bubble) is sent and the AI is interrupted to read it, one press | nudge sound + knight rider; no send sound |
| any | any | idle | Command-Shift-Enter | THE FORCE FULL SEND, cosmetic: sent; nothing to interrupt | nudge sound + knight rider; no send sound |

Across the table:

1. Sending never interrupts. The only interrupts are the empty Enter's nudge with something sent and unread, and the
   full send; there is no step between them and no second press (R046, R048).
2. Every sound and visual change input drives happens on the press, first; the server's later showing of the message
   is silent (R022).
3. One sound per press, never on key repeat (R091, R175).
4. Held bubbles and drafts are the person's; only a send or Command-Delete clears them (R060).
5. Command-Delete also removes every attachment waiting above the prompt (R061).
6. The rules live in the client policy (`window.star`), so they change live; the C++ gives the abilities (R196).

### How the window carries it out

The client policy's `prompt_key` decides; the window carries it out. "Empty" is whitespace only. Ready attachments
count as held. "Something sent and unread" is the server's queue for the session shown. "Working" is the server's state
alone, never the pressed look. The policy sees `Enter`, `Command+Enter` and `Command+Shift+Enter` whatever `ui_keys`
binds (fixed); its "working" is Busy, Working or Credits check (06). "Sent and unread" (`queued > 0`) includes both the server's queue and unhidden in-flight `view.outgoing` bubbles.
A hold joins the draft to the held bubble with a blank line. A send takes the held text and ready attachments as one
message, shown sending; a nudge clears a whitespace draft. In a full send (`Command+Enter` when `held or queued > 0`,
`#1063`), the draft joins the held bubble last and `interrupt` (`take_queue`) fires regardless of `busy` (deferring
via `wakeOnSend` if an upload or `Command-N` creation is still in flight), because the server checks its open turn and
queue together. Its plan in `window.star` and what reaches the AI (06 draws the nudge):

| press: prompt, held, queued/AI | plan | pokes the AI |
|---|---|---|
| Enter: text, any, any | hold | no |
| Enter: empty, yes, any | send | yes: the send |
| Enter: empty, none, working, sent and unread | nudge, take | yes: one take (R047) |
| Enter: empty, none, otherwise | nudge | no (R051) |
| Command-Enter: text, none, nothing sent and unread | send | yes: the send |
| Command-Enter: empty, none, nothing sent and unread | nudge | no |
| Command-Enter: empty, none, sent and unread (any AI state) | nudge, take | yes: one take (`#1063`, or `wakeOnSend`) |
| Command-Enter: text, none, sent and unread (any AI state) | nudge, interrupt, release | yes: the send, then a take (`#1063`) |
| Command-Enter: any, yes, any AI state | nudge, interrupt, release | yes: the send, then a take (`#1063`) |
| Command-Shift-Enter: empty, none, working | nudge, take | yes: one take, nothing sent (R056) |
| Command-Shift-Enter: empty, none, not working | nudge | no |
| Command-Shift-Enter: otherwise, working | nudge, interrupt, release | yes: the send, then a take (R056) |
| Command-Shift-Enter: otherwise, not working | nudge, release | yes: the send only (R053) |

**The order on each press.** In the frame that receives it, the sound is requested, then the held bubble, draft and
sending bubble change, then the action goes to the link without waiting; that frame draws the result (5.1), a sent
text standing where it was held, its dashes and breath stopped. The link, the server's answer (which replaces the
sending bubble in place, silently), the save to disk and decodes come later and hold no input. Plain typing runs no
policy code (R023).

### Every other key in the prompt

These act while the prompt has the focus and no picker takes the input. Each binding acts once per physical press and
drops the system's repeats (R165); text editing repeats as the platform does. On a PC, Command is Alt (10).

| key | does |
|---|---|
| Shift-Enter | a line feed at the caret; the transcript stays where it is |
| Command-Backspace, Command-Delete (`clear_draft_keys`) | clears the draft, the held bubble and every waiting attachment, and cancels an active goal via `/goal clear` (bound even on an empty composer while `goal_active`, `#1041`); `sounds.discard` only if draft, held or attachments were non-empty. The server's sent and unread messages stay |
| `ui_keys.remove_attachment` at the draft's start | removes the newest attachment |
| copy, cut | the selection; one holding a quote gives its Markdown and plays the copy cue (09) |
| Up, Down | in text, the caret one displayed line, never the account (R080); empty, prompt history (below) |
| Option-Left/Right, Option-Backspace/Delete | move or delete by word (11.1; mac mode in 10) |
| Tab after `/model `, `/effort `, `/account ` | completes or steps the value (10) |
| Command-Escape | sends a stop for the session shown, always, with no cue; the draft and held bubble stay (R158) |
| Command-M, Command-E | the model and effort pickers; the draft stays (R140) |

| key | value |
|---|---|
| `ui_keys.submit`, `queue`, `force_send` | `Enter`, `Command+Enter`, `Command+Shift+Enter` |
| `clear_draft_keys` | `Command+Backspace`, `Command+Delete` |
| `hold_on_enter` | true |

With `hold_on_enter` off (a fork), the hold rows go: Enter sends the draft and Command-Enter sends it as a queue
action, both with the send sound; the nudge rows stay. The help sheet follows it.

### Prompt history

Build this: in an empty prompt, Up and Down step through what was sent in this session, newest first, with no wrap and
no cue (R079). Up puts the newest in, the caret at its end, then each
older one, stopping at the oldest; Down goes back, past the newest to the empty prompt; held keys step on repeat. The
list is the window's own, per `(tab, session)` (`PromptCommands`, `src/prompt_history.h`, `#1056`): sent and unread
messages, the person's transcript entries, and submitted slash commands (`/model`, `/account`, `/clear`, `/name`,
`/goal <text>`, etc.) ordered at their `(transcriptSize, queuedCount)` position, restoring `/goal <text>` over the
transcript's bare goal echo; a run of one text appears once, and nothing is stored on disk. An edit, a send, a caret moved in a multi-line entry, Escape, or another tab or session ends the
browse, the text staying. A recall never replaces a draft; Enter treats it by the table.

| key | value |
|---|---|
| `ui_keys.history_previous`, `history_next` | `ArrowUp`, `ArrowDown` |
| `ui_flags.prompt_history`, `prompt_history_repeat` | true, true |

### Slash commands

Type a slash command as plain text. It looks like any draft. Enter, Command-Enter and Command-Shift-Enter
all run a recognized command as Enter does (8 December 2026 ruling, `window.star` function `_slash_command`).
This includes window commands, `/help`, commands in `prompt_commands` and notices for removed commands.
Running a command does not send the held bubble. An unrecognized slash line such as `/usr/local` is an ordinary
prompt and follows `hold_on_enter` and the prompting table (`#1023`). A window command runs
in the window and is never sent (10). A server command goes to the server as the person's text, with no sending
bubble and no cue, except `/goal <text>`, whose text goes as a prompt with the send sound. Words after a window
command that make no sense give one short line, and the draft stays.

### Escape, a held key, and what holds the prompt

- **Escape.** Build this: Escape goes by 10.11's order. It never touches the draft. On a terminal tab it goes to the
  shell (R160).
- **A held key.** Enter, Command-Enter, Command-Shift-Enter, Command-N and tab switching act once per press.
  The 17 December 2026 ruling supersedes R166. The default `repeating_keys` is empty. Up and Down repeat in the
  session menu and in prompt history (R133, R079).
- **The session menu open.** Build this: while the session menu is open, its keys are Up, Down, Enter and Escape; the
  bindings in `session_menu_passes` close it and act; every other key does nothing, nothing reaches the prompt, and
  neither the prompt caret nor any prompt selection highlight is drawn until the menu closes (R134, R136, R248).
- **The Disconnected card.** Nothing is sent and the draft stays; Command-Escape still sends its stop (R119, R158).
- **Closing a session.** On a standard AI tab, Command-W archives the shown session when another live session remains.
  On the last live session it does what `/clear` does and keeps the draft (8 December 2026 ruling). With the default
  `archive_clean_session_without_asking`, either action runs at once only when the draft, held bubble and queue are
  empty and the session itself passes `archivesWithoutAsking`. Otherwise the window asks “Archive {session}?” or
  “Clear {session}?” (R148, R149). Enter accepts and Escape cancels.

## 5.8 Queue and steering

1. Type and press Enter. The held bubble appears, dashed. Type and press Enter again. The next draft joins it after
   a blank line. Nothing is sent.
2. Empty Enter: the held bubble is sent (send sound). An idle AI starts on it. A working AI leaves it on the server,
   sent and unread, a sent bubble at the foot. Repeat 1 and 2 to stack more; each is its own bubble, oldest at the top.
3. Build this: every prompt the person sends while the AI works waits on the server, unread, until the turn ends or the
   person nudges; a send never interrupts.
4. While the AI works, the next empty Enter is the nudge: the server takes every sent and unread message, oldest first,
   joined by `take_queue.join`, into the running turn as one message (R049, R050). To a driver whose hello names
   `steer` (every harness today) it writes them into the turn, which the AI reads at its next tool boundary, and stops
   nothing, not even its child agents; to any other it gives them as the next turn's prompt. On Antigravity (`QUEUES`), where a
   steer into a sub-agent turn is a `session/prompt` of its own and sending a concurrent `session/prompt` while one is
   actively generating cancels the in-flight prompt, back-to-back steers are serialized strictly FIFO one at a time
   once the open prompt finishes its foreground model/tool step and parks waiting on background sub-agents, so earlier
   steers are never aborted, reordered, or stranded (R250). Moreover, Antigravity steers are held in the driver while any
   parent ACP tool call (`toolCallId` without `':'`, bounded by `PARENT_TOOL_HOLD_MAX_SECONDS = 120` s) is active and
   flushed at tool completion or assistant text streaming so `session/prompt` never queues invisibly behind a long
   parent tool loop (`NoSteerDuringQueueTool`); sub-agent MCP calls (`<subagentId>:<callId>`) are tracked separately so
   live person steers do not preempt a sub-agent MCP wait when no parent tool is active, and steered prompts on Codex,
   Antigravity ACP, and Muse attach pasted images via `with_images(..., prompt=said)` identically to initial prompts
   (R252).
5. With nothing sent and unread, the empty Enter is the cosmetic nudge, every press (R051).
6. At a turn's end without a nudge, the server gives the oldest sent and unread message as the next turn. Its arrival
   plays a sound only if no press already did.
7. Command-Enter with a held bubble, or with anything sent and unread (`queued > 0`, `#1063`), wakes/takes the queue: on
   an empty prompt with `queued > 0` it sends `take_queue`; with a held bubble or draft and `queued > 0` it runs the
   full send (steps 2 and 4 in one press, setting `wakeOnSend` if a send is still uploading or awaiting creation).

A message taken in stands as 5.5 says (R059).

| key | value |
|---|---|
| `take_queue.join` | `"\n\n"` (a blank line) |

## 5.9 Sounds

Slot names only; values, playback, the 5 ms cut and ducking are in 09. One sound per press, never on repeat (R175).

| event | slot |
|---|---|
| Enter on text joins the held bubble | `sounds.hold` |
| a send that goes: empty Enter with a held bubble, Command-Enter with text (nothing held and nothing sent and unread), a `hold_on_enter`-off send, `/goal <text>` | `sounds.send` |
| every nudge, real or cosmetic, and every full and force full send | `sounds.nudge` |
| Command-Delete with something to clear | `sounds.discard` |
| copy or cut of a quote in the prompt | the copy cue (09) |
| a refused send, a server command, Command-Escape, a history step, the server's later showing of a message | nothing |
