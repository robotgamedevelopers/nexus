# 5. The prompt: entry, queue, bubbles and balance

Line numbers: v1.0.19 (the tag installed on the owner's machine), in `src/`, `policy/rules/config.json` and
`policy/rules/client/window.star`. AGENTS.md is quoted from origin/main, which holds the owner's newest words; its line
numbers are origin/main's. Values are the shipped defaults (vanilla). A fork or a person may change any of them.

This part owns: every `prompt_style.*` value; the prompt's `ui_style` keys (`prompt_border_width`,
`insertion_caret_width`, `insertion_caret_min_width`, `caret_floor`, `selection_opacity`, `selection_pulse_amplitude`,
`prompt_markup_opacity`, `pending_dash_length`, `pending_dash_gap`); the held bubble's `transcript_style.pending_*`;
`ui_keys` `submit`, `queue`, `force_send`, `paste`, `remove_attachment`; `hold_on_enter`; `take_queue.join`; the
prompt's key tables in `window.star` (`clear_draft_keys`, `prompt_selection_shortcuts`); the sent-bubble balance
constants; the prompt's byte and paste limits. Referenced by key, owned elsewhere: bubble fill, radius, padding and
widths (04), the scanner and its clock (06), the attachment tray's look (07), glyph birth and the person flash (08),
every sound's value (09), commands and global keys (10), every sentence (02).

## 5.0 What it feels like

This is what using the prompt is like, said only where the code and AGENTS.md hold it.

- **Instant.** Every key press is answered on the press. The cue sounds before the work it starts, never on the
  server's reply (AGENTS.md:180, LOCKED rule 3). The bubble you sent shows at once, before the server has it, and the
  AI shows at work from the press (`FrameHost::submit`, `src/frame_host.cpp:1818-1836`; `cursorShown`,
  `src/frame_host.cpp:1044-1054`). Enter jumps the transcript to its newest line (`src/view.cpp:5739`, `:5197-5205`).
- **Never waiting.** No key waits on the server, a file or a decode. A large paste becomes an attachment that loads in
  the background while you type past it (AGENTS.md:282; `src/frame_host.cpp:2719-2725`). A held key does its act once:
  holding Enter never sends twice (`uiKey`, `src/view.cpp:1234-1240`).
- **Nothing lost.** A draft and a held message are yours. Only your send or Command-Delete clears them. They survive a
  quit, a crash and a restart (AGENTS.md:113, LOCKED rule 6). A send the link cut, or an upload that failed, comes back
  into the held bubble (`src/frame_host.cpp:586-596`, `:604-610`).
- **Calm.** Nothing stands under or around the prompt but its box: no labels, hints or placeholder (AGENTS.md:131).
  What moves is slow: the caret breathes on the scanner's 1.5 s cycle, and the held bubble's dashes march one
  dash and gap every 2 s while its text dims by a tenth and back over 2.8 s.
- **The eye rests in one place.** The prompt box is pinned to the window's foot. With one line, the caret always
  stands in the same spot. What you hold or send appears just above, at the foot of the conversation panel, on its
  right edge; the AI's state cell stands on the same row at the left. The queue grows upward from there; the prompt
  does not move (`src/view.cpp:5513-5545`, `:5659-5698`).

## 5.1 Words used here

- **Prompt.** The rounded box at the bottom of an AI tab, where the person types. Its text is the **draft**.
- **Held bubble** (AGENTS.md calls it the queued bubble). Text you pressed Enter on, kept in the window, not sent.
  Orange dashed, marching outline. Each Enter adds a line to the one bubble. Per AI tab (`Tab::held`, `src/model.h:96`).
- **Sending bubble.** A message from the press until the server acknowledges it (`View::outgoing`).
- **Queued bubble** (server queue). A message the server holds, unread, while the AI works (`Tab::queue`).
- **Sent bubble.** The person's message in the transcript. Sending, queued and sent bubbles have one look: "there are
  exactly two looks, queued and sent" (AGENTS.md:156).
- **Working / idle.** The AI's turn is open (the scanner sweeps) or not. For the keys this is the server's state only:
  Busy, Working or CreditsCheck (`src/view.cpp:5766-5769`).
- **Nudge.** The nudge cue plus the scanner's flash, dark and restart (06). A **real nudge** also takes the server's
  queue into the turn. A **cosmetic nudge** interrupts nothing.
- **Full send.** One press that sends the held bubble (and the draft, last) and interrupts the AI to read it.
- **k.** The person's text scale (zoom, 03). Every length in points below is multiplied by k.

## 5.2 Layout and balance

### The AI tab's column

From top to bottom an AI tab holds: the tab strip (03), the conversation panel (04), and the footer. The footer holds
the attachment tray (07, only when attachments wait), any voice trouble line (phone), and the prompt box. The footer has
`ui_style.footer_padding` above and below (`Part::Footer`, `src/view.cpp:451-454`). The panel and the prompt box are
both `prompt_style.width` percent of the window, centred, so they share a left and a right edge
(`src/view.cpp:336-344`, `:455-463`; the tray at `:1677`).

The panel's inside padding lines it up with the prompt (`Part::Conversation`, `src/view.cpp:367-370`):

- left: `ui_style.prompt_border_width + prompt_style.padding_x` (the **left edge inset**, `leftEdgeInset`,
  `:276-278`). The prompt's text, its caret, the AI's text and the state cell all start on this one edge.
- bottom: the **caret inset**, `max(0, (prompt_style.height - caret_height)/2 - caret_offset_y)` (`caretInset`,
  `:280-283`). It is the room under the caret in a one-line prompt.
- top: `ui_style.bubble_padding_y`; right: `ui_style.bubble_padding_x`.

A person's bubble (sending, queued, held, sent) sits in an entry pushed right by
`caret inset - bubble_padding_x` (`Part::Entry`, `src/view.cpp:376-381`), so its right edge stands one caret inset from
the panel's right side, the same as its bottom from the panel's foot, and the same as the caret's bottom from the
prompt's foot. At k = 1 with the shipped values every one of these is 24.6 points; the left edge inset is 23.4.

```
  |<-23.4->|                                                  |<-24.6->|
  .-------------------------------------------------------------------.  conversation panel
  |        AI reply text, wrapping at two thirds of the column ...    |
  |                                                                    |
  |        #                                 .---------------------.  |  state cell (06), left;
  |        ^ cell bottom = bubble bottom     | your last message    |  |  your bubble, right
  |                                          '---------------------'  |
  |                                                        24.6 v     |
  '-------------------------------------------------------------------'
                                 footer_padding
  .-------------------------------------------------------------------.  prompt box, 81.2 tall
  |        #|                                                          |  caret, 24.6 above the foot
  '-------------------------------------------------------------------'
                                 footer_padding
```

### How the layout keeps its weight

- While anything of yours waits at the foot (a sending, queued or held bubble), or your message is the last thing in
  the transcript, the state cell's row is taken out of the flow and pinned to the panel's foot, its bottom one caret
  inset up (`src/view.cpp:5519-5545`). It then stands beside your last bubble, not under it, and takes no height. A
  bubble that comes or goes does not push the cell, and the cell does not push the bubbles.
  Newest ruling, Glenn, 2026-12-05 (live): "I guess, maybe if you go past 50% then we need to put the human bubbles above it? That's OK when you do that." So the person's bubbles that share the bar's row stay beside it until the bar passes 50% of the row (a configurable share), then move to the line above the bar. v1.0.19 does not do this: the bubbles always stand beside the bar, whatever its length. In progress.
- Bubbles at the foot stand in this order, top to bottom: the server's queued bubbles (oldest first), the sending
  bubbles, then the held bubble last (`src/view.cpp:5679-5698`). Each is its own entry, `ui_style.entry_gap` apart
  (`Part::Column` row gap, `:646-652`). The held bubble is always the lowest, nearest the prompt.
- The transcript follows its end (`prUiFollowEnd`). Enter or Command-Enter with a draft or a held bubble moves it to its
  end on that press (`view.followEndTab`, `src/view.cpp:5739`, `:5197-5205`); the move is a jump, not a glide.
  Shift-Enter does not move it.
- The prompt grows upward from its pinned foot: the footer sits at the window's bottom and the panel above it shrinks
  (`Part::Transcript` flex-grow 1, `:635-641`). When a draft is sent the prompt drops back to one line and the panel
  grows down by the same amount; the caret returns to its one-line place.

### Narrow windows, tablets and phones

Widths are percentages, so the layout scales with the window. No minimum window width is set in the window code.

| Form | Prompt and panel width | Person bubble cap | Source |
|---|---|---|---|
| Desktop (macOS, Linux, Windows) | `prompt_style.width` | `ui_style.person_bubble_max_percent` (04) | `src/view.cpp:8925-8939` |
| Tablet (idiom `"pad"`) | the window less `ui_style.tablet_edge` each side: `100 * (W - 2*edge) / W` when `W > 2*edge` | full width when `ui_flags.mobile_full_width_replies` | `promptWidthFor`, `src/view.cpp:9731-9735`; `src/main_ios.cpp:452`, `src/main_android.cpp:629` |
| Phone (idiom `"phone"`) | `prompt_style.width` | full width, as above | same |

On a phone the prompt does not take the focus by itself (`focus_prompt` False, `window.star:763`); a tap on it brings
up the software keyboard and the window is laid out above it (docs/ios.md, docs/android.md; 10). A hardware keyboard,
when attached, is the input (AGENTS.md:292). The phone's prompt box holds a microphone button at its right end,
`prompt_style.gap` from the text, that dictates into the draft (`promptMic`, `src/view.cpp:1745-1760`).

In a narrow window a person's bubble keeps its cap as a share of the column; text wraps sooner, the balance below
picks a width no narrower than half the cap, and the prompt grows sooner to its line limit.

## 5.3 The prompt box

### What it is

A rounded box with a 1-point border. It holds the text area and, on a phone, the microphone. Its fill and border are
`prompt_style.fill` and `prompt_style.border`; all four corners are `prompt_style.radius` (`Part::Prompt` decoration,
`src/view.cpp:609-616`). It shows on every AI tab while its prompt is open; the dashboard and terminals have none.
Before the server is reached, the prompt is replaced by one plain line giving the link's state (AGENTS.md:130; 08).

Inside, the text area is "frameless": the kit's own square frame, border and focus ring are taken off, so the rounded
box is the only frame (`frameless`, `src/view.cpp:1765-1777`).

### Size and padding

With one line the box is `prompt_style.height` tall. The space above and below the text area is
`max(0, (height*k - oneLineArea)/2 - 1)`, where `oneLineArea = line_pitch*k + 2*4 + 2` is the kit text area's height
for one line (its own 4-point padding and 1-point border each side) (`oneLineArea`, `promptPadY`,
`src/view.cpp:253-261`). The left padding is `padding_x`, so the text starts at the left edge inset; the right padding
is `padding_x` (`:459-460`). Items in the box (text area, microphone) are `prompt_style.gap` apart and bottom-aligned
(`Part::Prompt` flex, `:685-690`).

At k = 1: 81.2 tall, 14.72 above and below the area, text 23.4 from the box's outer left edge.

### Lines, wrapping, growth and scrolling

The text wraps at the area's width, breaking inside a word that fits no line (`src/view.cpp:5207-5209`). The box grows
by one `ui_style.line_pitch` (03) per line, up to `prompt_style.max_lines` lines; past that the text scrolls inside the
area and the box stays at its largest (`promptRows`, `src/view.cpp:5723-5735`). The row count comes from the text's
height at the last layout. While the prompt holds a rendered quote, the area is exactly as tall as its text, clamped to
the same limit (`quoteAreaHeight`, `:5705-5716`). At k = 1 eight lines make the box 359.52 tall.

The draft holds at most `kPromptBytes`. Typed or pasted text past that is cut, and one line at the transcript's end says
how much (`ui_text.cut_prompt`, 02; `promptCut`, `src/view.cpp:9049`; `src/frame_host.cpp:2727-2737`). Holding text
whose joined held bubble would pass the limit is refused with `ui_text.combined_message_limit`
(`src/view.cpp:5879-5883`).

### Focus

On a desktop and a tablet the prompt takes the focus every frame unless a picker, a secret or account dialog, the find
bar or a tap that ended editing holds it (`src/view.cpp:6822-6827`; `focus_prompt`, `window.star:763`). So typing
anywhere in an AI tab types into the prompt. While the Disconnected card stands, the prompt has no focus and no caret,
and Enter leaves the draft as it was (AGENTS.md:226; 07).

### Values

| key | value | source | configurable |
|---|---|---|---|
| `prompt_style.width` | `98` | config.json | `prompt_style.width` |
| `prompt_style.fill` | `"#272728"` | config.json | `prompt_style.fill` |
| `prompt_style.border` | `"#3a3a3a"` | config.json | `prompt_style.border` |
| `prompt_style.ink` | `"#f3f3f3"` | config.json | `prompt_style.ink` |
| `prompt_style.radius` | `20.16` | config.json | `prompt_style.radius` |
| `prompt_style.bold` | `false` | config.json | `prompt_style.bold` |
| `prompt_style.text_peak` | `1.8` | config.json | `prompt_style.text_peak` |
| `prompt_style.height` | `style::kPromptHeight` = `2.9f * kU` (81.2) | src/style.h:31 | `prompt_style.height` (not in config.json) |
| `prompt_style.padding_x` | `style::kPromptPadX` = `0.8f * kU` (22.4) | src/style.h:33 | `prompt_style.padding_x` (not in config.json) |
| `prompt_style.gap` | `style::kPromptGap` = `0.72f * kU` (20.16) | src/style.h:34 | `prompt_style.gap` (not in config.json) |
| `prompt_style.max_lines` | `style::kPromptMaxLines` = `8` | src/style.h:35 | `prompt_style.max_lines` (not in config.json) |
| `ui_style.prompt_border_width` | `1` | config.json | `ui_style.prompt_border_width` |
| `const:src/view.cpp:254:oneLineArea` | `linePitch * k + 2 * 4 + 2` | src/view.cpp:254 | not yet configurable |
| `const:src/view.cpp:260:promptPadY` | `max(0, (height*k - oneLineArea)/2 - 1)` | src/view.cpp:260 | not yet configurable |
| `const:src/view.h:1051:kPromptBytes` | `32 * 1024` | src/view.h:1051 | not yet configurable |

`prompt_style.text_peak` is the draft's brightness on an HDR display: its ink is drawn at
`clamp(headroom, 1, text_peak)` (`src/view.cpp:6785`, `:6880`). `bold` sets the Strong role for the draft.

## 5.4 Typing

### Text and Markdown as it is typed

The draft is drawn in the Body role (Strong with `prompt_style.bold`), secondary tone, in `prompt_style.ink`. The
person's basic Markdown renders as typed, with the same parse as the sent bubble (AGENTS.md:134, Glenn 2026-12-01:
"the idea is that markdown renders as it's typed"). The prompt has seven text styles (`src/view.cpp:6130-6133`,
`:6678-6685`):

| Style | Look |
|---|---|
| text | Body (Strong when bold) |
| quote | the quote's regular weight and muted ink (quote look, 04) |
| emphasis `*x*`, `_x_` | italic at the prompt's own weight |
| strong `**x**` | bold |
| strong emphasis | bold italic |
| inline code | the bubble's inline-code look: mono face, on `transcript_style.code_fill` with `code_radius` corners (04) |
| hidden | a finished span's markers, out of sight |

A face shows from the frame its closing marker is typed, with nothing else on the line moving (AGENTS.md:134). The
window asks for one more layout round in that frame so no frame shows the old faces (`promptRestyleRound`,
`src/view.cpp:6273-6278`). Only the first `kPromptStyledSpans` spans take faces; spans after them show as typed, their
markers dimmed and code on a highlight fill (`:6162-6181`). Headings, lists, code blocks, rules and tables are not drawn
in the prompt; their markers show dimmed. A link shows in the link ink (04) with its source in sight. With
`transcript_style.markdown` false only quotes are styled (`promptMarkdown`, `:6374-6420`).

### Markers hidden unless the caret is in the span

A finished span's markers (`*`, `**`, `` ` ``) stay characters of the draft: the caret, a selection, a copy and the bytes
sent step over each one. Out of sight they are set at a hundredth of a point, with no line height and no ink
(`hiddenLook`, `src/view.cpp:3447-3458`). They come back, at `ui_style.prompt_markup_opacity` of the prompt's ink,
while the prompt has the focus and the caret is in the span or on either edge of it, or a selection overlaps it. One
exception: the caret standing on the edge because the person just typed the closing marker leaves them hidden until
the caret moves (`view.promptSettled`, `:6197-6206`). Markers hide only where the bubble's parse makes a span:
`snake_case_name` and `*.cpp and *.h` keep every character; `2*3*4` draws 3 italic (AGENTS.md:134).

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.prompt_markup_opacity` | `0.5` | config.json | `ui_style.prompt_markup_opacity` |
| `const:src/view.cpp:6162:kPromptStyledSpans` | `64` | src/view.cpp:6162 | not yet configurable |
| `const:src/view.cpp:3451:hidden marker size` | `0.01f` points | src/view.cpp:3451 | not yet configurable |

### The caret

**Look.** A rounded orange block, `prompt_style.caret_height` tall and `caret_height * caret_aspect` wide, corners
`caret_radius` (`segmentSize`, `src/window_app.h:72-75`). It is drawn as one lamp of the scanner, with the lamp's
whiter core and its glow (06), in `prompt_style.caret_ink` (`promptCaret`, `src/view.cpp:6027-6107`). It is the same
size and shape as the state cell, and stands on the same left edge (AGENTS.md:208-209 via the scanner rule; Glenn
2026-11-30: the orange cursor "lines up vertically with the first pip in the knight rider bar always",
`src/view.cpp:263-266`).

**Place.** Centred on the caret's line, moved down `caret_offset_y`, kept inside the field. At the end of the text
(no line feed last) it stands `caret_gap` after the last character. Inside the text it is thin:
`max(insertion_caret_min_width, insertion_caret_width * k)`, rounded to whole device pixels, centred on the insertion
point (`:6071-6082`). At the end of a hidden closing marker it takes its line's top and bottom from the last visible
text (`:6044-6062`). It shows only while the prompt has the focus, nothing is selected, and no picker or secret card
takes the input (`:6028-6031`).

**Light.** Verified: the caret's light is the scanner's one-pip pulse half a cycle out of phase, on the same clock as
the tab's scanner (`PipPulse::opposite`, `src/scanner_glow.h:232-235`; `promptLamp`, `src/view.cpp:5993-6000`; Glenn,
2026-11-30: "make the prompt orange equivalent to a one pip knight rider bar (but have it out of phase, thanks!)"). So
its cycle, curve, motion, floor and HDR peak are the scanner's (`transcript_style.scanner_seconds`, `scanner_curve`,
`scanner_motion`, `scanner_pulse_floor`, `scanner_peak`; values in 06; the cycle is 1.5 s). When the blue pip is
bright the caret is dim. It never blinks off. When animation may not run (Reduce Motion, or power saving per 08) it
is held fully lit.

| key | value | source | configurable |
|---|---|---|---|
| `prompt_style.caret_ink` | `"#ff801f"` | config.json | `prompt_style.caret_ink` |
| `prompt_style.caret_height` | `28` (refused above `kBodySize`) | config.json; cap src/window_app.cpp:883 | `prompt_style.caret_height` |
| `prompt_style.caret_aspect` | `0.618034` | config.json | `prompt_style.caret_aspect` |
| `prompt_style.caret_radius` | `3.36` | config.json | `prompt_style.caret_radius` |
| `prompt_style.caret_offset_y` | `2` | config.json | `prompt_style.caret_offset_y` |
| `prompt_style.caret_gap` | `2` | config.json | `prompt_style.caret_gap` |
| `ui_style.insertion_caret_width` | `2.5` | config.json | `ui_style.insertion_caret_width` |
| `ui_style.insertion_caret_min_width` | `2` | config.json | `ui_style.insertion_caret_min_width` |
| `const:src/scanner_glow.h:235:caret phase` | `light(running + seconds / 2)` | src/scanner_glow.h:235 | not yet configurable |

### The prompt pulse (what the caret_* timing keys drive)

Verified: `caret_seconds`, `caret_hold`, `caret_bottom_hold`, `caret_fall_ratio`, `caret_curve`, `caret_motion`,
`caret_peak` and `ui_style.caret_floor` do not time the caret. They drive the **prompt pulse** (`promptPulseGain`,
`src/view.cpp:5947-5962`), used by two things only: the prompt's selection fill (`:6700`) and the "Connecting" line
(`:6024`; 08). The modal outline and the goal outline use the caret's lamp instead (`:1402-1412`, `:6532`).

`window.star _prompt_style` builds `caret_curve` when the policy gives none (`window.star:26-42`): holds of
`caret_hold` (top) and `caret_bottom_hold` (bottom), each at most 0.45 of the cycle; the rise takes
`(1 - holds)/(1 + caret_fall_ratio)` of the cycle and the fall `caret_fall_ratio` times that. Each frame the gain
is `round(64 * (caret_floor + (peak - caret_floor) * (0.5 + amplitude * (wave - 0.5)))) / 64`, with `wave` the curve
sampled at `time mod caret_seconds` (1 when animation may not run), `peak = clamp(headroom, 1, caret_peak)`, and
`amplitude` 1 for the connecting line and `selection_pulse_amplitude` for the selection. With the shipped values: rise
0.533 s, hold lit 0.1 s, fall 1.067 s, hold low 0.1 s. The C++ rise-and-hold arithmetic at `:5950-5956` is used only when
the curve is empty, which the shipped policy never gives.

| key | value | source | configurable |
|---|---|---|---|
| `prompt_style.caret_seconds` | `1.8` | config.json | `prompt_style.caret_seconds` |
| `prompt_style.caret_hold` | `0.1` | config.json | `prompt_style.caret_hold` |
| `prompt_style.caret_bottom_hold` | `0.1` | config.json | `prompt_style.caret_bottom_hold` (read by window.star only) |
| `prompt_style.caret_fall_ratio` | `2` | config.json | `prompt_style.caret_fall_ratio` |
| `prompt_style.caret_peak` | `3` | config.json | `prompt_style.caret_peak` |
| `window.star:_prompt_style[caret_curve]` | computed: `[[0,0],[0.296296,1],[0.351852,1],[0.944444,0],[1,0]]` | window.star:28-38 | `prompt_style.caret_curve` |
| `window.star:_prompt_style[caret_motion]` | `"ease"` | window.star:40-41 | `prompt_style.caret_motion` (`"ease"` or `"linear"`) |
| `window.star:_prompt_style[hold cap]` | `0.45` | window.star:30-31 | not yet configurable |
| `ui_style.caret_floor` | `0.48` | config.json | `ui_style.caret_floor` |

### Selection

A selection in the prompt is filled with `caret_ink` at the prompt pulse's gain, moving
`selection_pulse_amplitude` of the pulse's range around its middle, at `selection_opacity` (`src/view.cpp:6697-6703`).
`prompt_style.selection` is not used in the prompt: it is the transcript's selection colour and the kit theme's
(`:2968`, `:4357`, `:8852`). Command-Shift-Left and Command-Shift-Right select to the start or end of the whole draft,
across lines (`prompt_selection_shortcuts`, `window.star:814-815`; AGENTS.md:499). Shift with the arrows and the word
keys extend a selection as the platform's text field does (Prax; 10 for mac mode). A selection holds a quote whole or
not at all (`snapPromptOffset`, `:6862-6873`).

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.selection_opacity` | `0.42` | config.json | `ui_style.selection_opacity` |
| `ui_style.selection_pulse_amplitude` | `0.25` | config.json | `ui_style.selection_pulse_amplitude` |
| `prompt_style.selection` | `0x3d5a80` | src/window_app.h:64 | `prompt_style.selection` (not in config.json) |
| `window.star:prompt_selection_shortcuts` | `{"Command+Shift+ArrowLeft": "start", "Command+Shift+ArrowRight": "end"}` | window.star:814 | `prompt_selection_shortcuts` |

### Quotes in the prompt

A double-click or double tap on a transcript paragraph appends it to the draft as `> ` lines and two line feeds, the
caret at the end (AGENTS.md:133; gesture in 04, 10). The prompt draws it rendered: a bar on the caret's left edge, the
text after it in the muted ink, one quote gap above and below, one unit the caret steps over and Backspace or Delete
removes whole
(`quoteIntoPrompt`, `src/view.cpp:9140`; `promptQuoteBars`, `:6301`; look values in 04). A copy or cut of a selection
holding a quote gives the draft's `> ` Markdown (`:6655-6670`).

### Paste, images and attachments

Command-V (`ui_keys.paste`) reads the clipboard off the frame thread (`readClipboard`, `src/main.cpp:678-684`):

- Text under `pastePreviewBytes` goes into the draft at once, at the caret, cut to the room left (`src/frame_host.cpp:2726-2737`).
- Text of `pastePreviewBytes` or more becomes an attachment named `pasted.txt` (`:2722-2725`).
- A clipboard image or file, or a file dropped on the window, becomes an attachment.

An attachment shows at once, loading, in the tray above the prompt (look in 07), and its read and checks run off the
frame thread; its end flips it to ready or failed and never touches the draft or the caret (AGENTS.md:282). Enter and
Command-Enter send the ready ones, each a line naming its file ahead of the text; a loading or failed one stays above
the prompt for the next message (`src/frame_host.cpp:1790-1800`). A pasted image is its own bubble, with no fill or
outline, its corners rounded (AGENTS.md:283; 04). `ui_keys.remove_attachment` with the caret at the draft's start and
nothing selected removes the newest attachment (`src/view.cpp:6631-6637`); Command-Delete removes them all (5.7). A
click on an attachment does nothing (AGENTS.md:283).

| key | value | source | configurable |
|---|---|---|---|
| `ui_keys.paste` | `"Command+V"` (Control+V on a PC with mac mode off, `window.star:291-298`) | config.json | `ui_keys.paste` |
| `ui_keys.remove_attachment` | `"Backspace"` | config.json | `ui_keys.remove_attachment` |
| `const:src/frame_host.h:273:pastePreviewBytes` | `4096` | src/frame_host.h:273 | not yet configurable |

### Draft keeping

- Each AI tab keeps its own draft and its own held bubble. Coming back to a tab puts the caret at the draft's end
  (`src/view.cpp:6902-6913`).
- Within one tab, each session keeps its draft: switching the session shown puts the old draft aside and brings the
  new session's back (`Mirror::swapDraft`, `src/sync/mirror.cpp:94-100`). The held bubble belongs to the tab and stays
  across a session switch (`Mirror::restart`, `:85-91`).
- Every AI tab's held bubble and draft are saved by server and AI name whenever either changes, off the frame thread,
  and come back held and drafted at the next launch (AGENTS.md:113; `ComposerKeeper`, `src/tab_order.h:358-360`). A
  saved draft that meets a draft already there is joined before it with `kKeptJoin` (`src/tab_order.cpp:1007-1012`).
- A draft whose AI is removed is kept and given back when an AI of that name returns (AGENTS.md:112).
- Nothing but the person's send or Command-Delete clears a draft or a held bubble (LOCKED rule 6).

## 5.5 The bubbles above the prompt

All of a person's bubbles share one shape: fill `transcript_style.fill`, corners `transcript_style.radius`, padding
`ui_style.bubble_padding_y` / `bubble_padding_x`, at most `ui_style.person_bubble_max_percent` of the column, right-aligned
(`Part::PendingBubble` and `Part::PersonBubble`, `src/view.cpp:433-439`, `:563-575`; values in 04). Text is the
person's ink and weight (04). Images stand above the text, each its own bubble (AGENTS.md:283).

### Held bubble (orange dashed)

**When.** From the first Enter on text until a send or Command-Delete. Only in its own tab.

**Look.** The bubble with a dashed outline drawn over it, inside its edge: `pending_outline_width` wide, in
`prompt_style.caret_ink` at full light (not pulsing), corners `transcript_style.radius * k` less half the stroke
(`paintBubbleOutline`, `src/view.cpp:901-920`). Dashes are `pending_dash_length` stroke widths long with
`pending_dash_gap` widths between (9 and 6 points at k = 1). Several Enters add lines to the one bubble, joined by a line
feed (`Model::hold_draft`, `src/model.cpp:135-142`); it is balanced as a sent bubble is (5.6).

**Motion.** Two slow motions, both stopped when animation may not run (`src/view.cpp:5659-5676`):

- The dashes march: the dash offset moves one whole pattern (5 stroke widths, 15 points at k = 1) every
  `pending_dash_seconds`, in 64 steps a cycle, linearly (`:914`, `:5673`).
- The text breathes: its ink gain is `1 - pending_text_pulse * (0.5 - 0.5 cos(2 pi t / pending_text_seconds))`, a raised
  cosine from full to 90% and back (`:5663-5665`).

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.pending_outline_width` | `3` | config.json | `transcript_style.pending_outline_width` (0 draws none) |
| `ui_style.pending_dash_length` | `3` | config.json | `ui_style.pending_dash_length` |
| `ui_style.pending_dash_gap` | `2` | config.json | `ui_style.pending_dash_gap` |
| `transcript_style.pending_dash_seconds` | `2` | src/window_app.h:166 | `transcript_style.pending_dash_seconds` (not in config.json; 0 stops the march) |
| `transcript_style.pending_text_pulse` | `0.10f` | src/window_app.h:167 | `transcript_style.pending_text_pulse` (not in config.json) |
| `transcript_style.pending_text_seconds` | `2.8f` | src/window_app.h:167 | `transcript_style.pending_text_seconds` (not in config.json) |
| `const:src/view.cpp:914:dash march` | `dashOffset = -5 * width * step / 64` | src/view.cpp:914 | not yet configurable |
| `const:src/model.cpp:138:held join` | `'\n'` | src/model.cpp:138 | not yet configurable |

### Sending bubble

**When.** From the press that sends until the server acknowledges the action (`src/frame_host.cpp:692-696`). A message
with attachments shows sending, its images at its top from the first frame, while the upload runs
(`:1836-1839`). A server command (`/model`, `/effort` and the like, but not `/goal <text>`) shows no sending bubble
(`:1820-1830`).

**Look.** The sent look: no outline, no motion. While it shows over the server's idle, the AI shows at work (the
scanner, 06) from the press (`cursorShown`, `src/frame_host.cpp:1044-1054`; AGENTS.md:217-221).

### Queued bubbles (sent, waiting on the server)

**When.** While the AI works, what was sent waits in the server's queue, unread. The window mirrors that queue
(`Mirror`, `src/sync/mirror.cpp:285-307`) and draws each prompt in it as a sent bubble, oldest first, above any sending
and held bubble (`src/view.cpp:5679-5688`). "A prompt the server holds in its queue shows as a sent bubble, nothing
more: there is no third look" (`:5677-5678`).

**How it ends.** At the turn's end the server gives the next queued prompt as a new turn; on a take (5.8) the server
writes every queued prompt into the running turn. Either way the bubble leaves the foot and the message stands in the
transcript where it was taken in, below all the AI's text shown then (AGENTS.md:203).

### Sent bubble

The person's message in the transcript (look and placement in 04). A message that arrives makes no second send cue: the
press already played it (`blipped_`, `src/frame_host.cpp:676-688`). The **person flash** brightens a just-sent message's
text (`transcript_style.person_flash_peak`, `person_flash_seconds`; 08). With the shipped `person_flash_peak` of 1 no
flash is drawn: the code adds one only when the peak is above 1 (`src/view.cpp:5903`, `:5933-5935`).

### Refused

There is no refused bubble. A send the window refuses locally (no session yet, a model limit with no choice on its
way, an upload running, a sign-in that takes Enter, an over-long prompt: `sendRefused`, `src/frame_host.cpp:1023-1039`)
plays no cue, leaves the draft and the held bubble as they were, and says why in one line at the transcript's end
(`view.problem`, drawn as a caption bubble, `src/view.cpp:5387-5389`; look in 04, words in 02). That line goes at the
person's next key (`src/frame_host.cpp:2526-2535`). A send the server refuses comes back as the server's answer in the
transcript (04). A send the link cut, or an upload that failed, puts its text back into the held bubble, oldest first,
and the attachments back above the prompt (`:586-596`, `:604-610`).

## 5.6 Balancing a person's bubble

A person's bubble does not simply fill to its cap. It takes the one width that balances all its lines, so no line is
left with one word alone (AGENTS.md:503, Glenn 2026-12-02: "what width balances all paras best", "considering all
lines"; "you should wholistically balance the whole thing."). This applies to sending, queued, held and sent bubbles
alike (`balanceSentBubble`, `src/view.cpp:3279-3288`, called at `:5043`, `:5667`, `:5686`, `:5695`).

The measure (`balancedSentMaxWidth`, `measureBalancedWidth`, `src/view.cpp:3092-3277`):

1. The **cap** is the bubble's widest text width: the entry's width times `person_bubble_max_percent`, less the padding
   both sides (`personRoom`, `:3073-3078`).
2. Each paragraph is measured as the bubble draws it: without its Markdown marks, in its face, in the room its indent
   leaves (a quote's bar and gap, a list's gutter). A code block, table or image, or a word wider than the cap, keeps
   the cap (no balancing).
3. If no paragraph wraps at the cap, the cap stays.
4. Widths are tried from the cap down, each half a point under the widest line of the last wrap, down to the larger of
   half the cap or the widest word, at most 128 tries. A run that takes five lines or more at the cap is a **long run**;
   if any run is long, each step is also at least a hundredth of the span from the cap to the narrowest.
5. Each width's cost: for every line of every run that wraps, the room the line leaves as a share of that wrap's widest
   line, squared; the run's last line counts three times. A long run counts only its last line, and only the part of
   its room past two fifths. One-line runs cost nothing. The cheapest wins; a tie goes to the wider.
6. The bubble's max width becomes that wrap's widest line plus one point, never past the width it was broken at, plus
   the padding. If that is within half a point of the cap, the cap stays.

Results are kept per text, face and room (`View::balancedWidths`, cleared at 512 entries), so redrawing a bubble does
no text layout.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:3208:long run` | five lines or more (`run > 4`) | src/view.cpp:3208 | not yet configurable |
| `const:src/view.cpp:3247:narrowest` | `max(longest - 0.5, innerCap / 2)` | src/view.cpp:3247 | not yet configurable |
| `const:src/view.cpp:3249:long-run stride` | `(innerCap - narrowest) / 100` | src/view.cpp:3249 | not yet configurable |
| `const:src/view.cpp:3250:tries` | `128` | src/view.cpp:3250 | not yet configurable |
| `const:src/view.cpp:3262:long-run allowance` | `0.4` (last line at least three fifths is free) | src/view.cpp:3262 | not yet configurable |
| `const:src/view.cpp:3263:last-line weight` | `3` | src/view.cpp:3263 | not yet configurable |
| `const:src/view.cpp:3269:step` | `0.5` points | src/view.cpp:3269 | not yet configurable |
| `const:src/view.cpp:3274:spare` | `ceil(best) + 1` points | src/view.cpp:3274 | not yet configurable |
| `const:src/view.cpp:3116:cache` | `512` texts | src/view.cpp:3116 | not yet configurable |

## 5.7 Keys in the prompt

### The LOCKED table, reproduced exactly

AGENTS.md:151-186 (origin/main), "Prompts and sending (LOCKED, Glenn, 2026-12-02: "the design is now locked. no more
changes to prompting and queing, knight rider, sounds, interrupt, nudge, and full send OK?"; "agents.md should be very
clear and detailed on how the prompts and sending works, including everything we have talked about and clarified
tonight." / "if these things ever change i'm going to be very angry.")". The table, verbatim:

| Prompt | Queued bubble | AI | Key | What happens | Sound and effect, on the press |
|---|---|---|---|---|---|
| text | any | any | Enter | the text joins the queued bubble (it queues) | hold sound |
| empty | yes | any | Enter | the queued bubble is sent | send sound |
| empty | no | working, something sent and unread | Enter | THE NUDGE: the real interrupt; the AI reads what was sent | nudge sound + knight rider; no send sound |
| empty | no | working, nothing sent and unread | Enter | cosmetic nudge, nothing sent, nothing stopped | nudge sound + knight rider |
| empty | no | idle | Enter | cosmetic nudge, nothing sent | nudge sound + knight rider |
| any | yes | working | Command-Enter | THE FULL SEND: the queued bubble (and any draft, last) is sent and the AI is interrupted to read it, one press | nudge sound + knight rider; no send sound |
| any | yes | idle | Command-Enter | THE FULL SEND, cosmetic: the queued bubble (and any draft) is sent; nothing to interrupt | nudge sound + knight rider; no send sound |
| text | no | any | Command-Enter | sent normally: no full send, no interrupt ("when i go cmd-enter, but there is no *queue*, that does not mean a "full send". it just means send normally") | send sound |
| empty | no | any | Command-Enter | the cosmetic nudge, never a take or an interrupt ("cmd-enter on nothing." "--> cosmetic nudge.", Glenn, 2026-12-03) | nudge sound + knight rider |
| any | any | working | Command-Shift-Enter | THE FORCE FULL SEND: the prompt (and any queued bubble) is sent and the AI is interrupted to read it, one press ("if i have no queued bubbles and i go cmd-shift-enter, that is force full send") | nudge sound + knight rider; no send sound |
| any | any | idle | Command-Shift-Enter | THE FORCE FULL SEND, cosmetic: sent; nothing to interrupt | nudge sound + knight rider; no send sound |

"Rules that hold across the table" (AGENTS.md:176-184), verbatim in part: "1. Sending never interrupts. The only
interrupts are the empty Enter's nudge with something sent and unread, and the full send." "3. Every sound and every
visual change that input drives happens on the input event, first, before the work it starts and never on the server's
round trip". "4. One sound per press, never on key repeat." "6. Queued bubbles and drafts are the person's ... Nothing
but the person's send or Command-Delete clears them". "7. These rules live in the client policy
(policy/rules/client/window.star)". "8. Command-Delete also takes away every attachment waiting above the prompt".

### Where the code matches

The policy `prompt_key` (`window.star:1088-1168`) decides; the C++ (`promptKey`, `src/view.cpp:5737-5935`) carries it
out. "Empty" means whitespace only. "Held" counts ready attachments as held (`src/view.cpp:5770`). "Unread" is the
server queue's length (`tab.queue.size()`).

| Row | Policy answer (window.star) | C++ effect, in order (src/view.cpp) |
|---|---|---|
| text, Enter | `hold` (:1163-1164) | joins the held bubble; `sounds.hold` if it joined (:5884-5887) |
| empty, held, Enter | `release` (:1161-1162) | `sounds.send`; held text and ready attachments go as one Queue action, shown sending; held clears (:5888-5911) |
| empty, not held, working, unread > 0, Enter | `nudge`, `take_queue` (:1140-1142) | draft cleared; `sounds.nudge`; scanner nudge; TakeQueue sent (:5775-5783, :5839-5849) |
| empty, not held, otherwise, Enter | `nudge` (:1143) | draft cleared; `sounds.nudge`; scanner nudge; nothing sent |
| held, Command-Enter | `nudge`, `interrupt` (working only), `release` (:1157-1160) | `sounds.nudge`, scanner nudge; draft joins last; the bubble goes; TakeQueue when working (:5913-5914) |
| text, not held, Command-Enter | `release` (:1161-1162) | `sounds.send`; the draft goes |
| empty, not held, Command-Enter | `nudge` (:1138-1139) | cosmetic nudge, never a take |
| Command-Shift-Enter | as the full send (:1157-1160) | with nothing held and an empty draft, nothing is sent, but TakeQueue still goes while working |

Every row matches the table for a draft not starting with `/`.

A draft starting with `/` skips the table (`window.star:1144`): Enter sends it at once, Command-Enter queues it alone
and Command-Shift-Enter does nothing (Disagreement 4). Window commands are caught before the table
(`window.star:1092-1124`; `src/view.cpp:5741-5757`; 10).

### The order of motion on each press

Everything below happens inside the one frame that handles the key, in this order. The cue is started before the frame
is drawn; the model change is drawn by that frame's layout. (Whether every case shows in the same frame or the next is
not stated by the code: see Undetermined.)

**Enter on text (hold).** 1. The key is captured on the prompt box; a repeat is dropped. 2. The policy answers `hold`.
3. The draft joins the held bubble; the draft empties. 4. `sounds.hold`. 5. The transcript jumps to its end. Drawn:
the prompt drops to one line, the held bubble appears (or grows by a line) at the panel's foot, dashed and marching;
the state cell moves to its row.

**Empty Enter with a held bubble (release).** 1. `sounds.send`, first. 2. The held text goes as one Queue action;
the sending bubble is pushed. 3. The held bubble clears. Drawn: in the held bubble's place, the lowest at the foot, the
same text stands in the sent look; the dashes and the text's breath stop; nothing else moves. If the AI was idle, the
scanner starts at once.

**Empty Enter while working with prompts unread (the nudge).** 1. `sounds.nudge`. 2. The scanner flashes, goes dark
and restarts from the left (06). 3. TakeQueue is sent. Later, the queued bubbles leave the foot as the server writes them
into the turn; no send cue plays for them.

**Command-Enter, full send.** 1. `sounds.nudge` and the scanner nudge. 2. The draft, if any, joins the held bubble
last. 3. The bubble goes (sending). 4. While working, TakeQueue follows on the link, in order.

**Server echo.** Silent (`src/frame_host.cpp:676-688`); the sending bubble gives way, in place, to the server's queued
bubble or the transcript entry.

### Every key in the prompt

All keys below are captured only while the prompt has the focus and no picker takes the input. Each runs once per
physical press; repeats are claimed and dropped (`uiKey`, `src/view.cpp:1234-1240`), except text editing, which repeats
as the platform's does. While an input method composes, Enter and Escape are the input method's
(`src/view.cpp:6894`, `:7518-7528`).

| Key | Does | Source |
|---|---|---|
| `ui_keys.submit` (Enter) | the LOCKED table's Enter | `src/view.cpp:6640`, `:6895-6896` |
| `ui_keys.queue` (Command-Enter) | the table's Command-Enter | `:6641`, `:6897-6898` |
| `ui_keys.force_send` (Command-Shift-Enter) | the table's Command-Shift-Enter | `:6642`, `:6899-6900` |
| Shift-Enter | a line feed at the caret; the transcript stays where it is | the text area (Prax); help row `newline`, `window.star:530`; AGENTS.md:472 |
| `clear_draft_keys` (Command-Backspace, Command-Delete) | `clear_composer`: stops the goal's future reminders, removes every waiting attachment, clears the held bubble and the draft; `sounds.discard` if any of them held something. The server's queued bubbles stay. | `window.star:1057-1058`; `src/view.cpp:7882-7896` |
| `ui_keys.remove_attachment` (Backspace) at the draft's start, nothing selected | removes the newest attachment | `src/view.cpp:6631-6637` |
| `ui_keys.paste` (Command-V) | paste (5.4) | `:6645-6647` |
| `ui_keys.copy`, `ui_keys.cut` | copy or cut the selection; one holding a quote gives its Markdown and plays the copy cue (09) | `:6650-6672`; keys in 10 |
| Command-Shift-Left / -Right | select to the draft's start / end | `window.star:814-815` |
| Up, Down | move the caret one displayed line, soft wraps included; never switch the account (`account_switch_keys` is empty) | Prax; `window.star:1046-1050`; AGENTS.md:371 |
| Option-Left/Right, Option-Backspace/Delete (Super, or Control with mac mode off, on a PC) | move or delete by word | help rows `word_move`, `word_delete`, `window.star:538-540` |
| Tab after `/model `, `/effort `, `/select ` | completes or steps the value | `window.star:997-1012`; 10 |
| Escape | backs out one context: a picker, the find bar, an output selection, a dialog; with none open, hides the overlay. The draft is untouched. On a terminal tab Escape is the terminal's. | `src/view.cpp:7514-7529`; AGENTS.md:127, :96, :346 |
| Command-Escape (`window_keys` `stop`) | sends a stop to the server for the session shown, always; no cue; the draft and the held bubble stay | `window.star:664`; `src/view.cpp:8039-8041`; `src/frame_host.cpp:1895-1903`; AGENTS.md:127, :200 |
| Command-M, Command-E | the model and effort pickers; the draft stays and comes back after | 07, 10; AGENTS.md:129 |
| A key held down | its act once; the OS's repeats do nothing for Enter, Command-Enter, Command-Shift-Enter and every binding | `src/view.cpp:6638-6639`, `:1234-1240` |

| key | value | source | configurable |
|---|---|---|---|
| `ui_keys.submit` | `"Enter"` | config.json | `ui_keys.submit` (the policy still sees `"Enter"`) |
| `ui_keys.queue` | `"Command+Enter"` | config.json | `ui_keys.queue` (the policy still sees `"Command+Enter"`) |
| `ui_keys.force_send` | `"Command+Shift+Enter"` | config.json | `ui_keys.force_send` (the policy still sees `"Command+Shift+Enter"`) |
| `window.star:clear_draft_keys` | `["Command+Backspace", "Command+Delete"]` | window.star:1057 | `clear_draft_keys` |
| `hold_on_enter` | `true` | config.json | `hold_on_enter` |

On a PC keyboard "Command" is Alt, the key left of the space bar (`src/style.h:92-101`; 10).

### hold_on_enter

With `hold_on_enter` true (shipped), the table above holds. With it false (a fork), the table's hold rows go: Enter
sends the draft (`send`) and Command-Enter queues it (`queue`), with the send cue for both; the empty Enter's nudge and
take and the Command-Enter on nothing stay (`window.star:1138-1143`, `:1165-1168`). The help sheet's rows and intro
follow it (`window.star:457-463`, `:609-616`; words in 02).

### Slash commands in the prompt

A slash command is typed as plain text and drawn as any draft: no colour, chip or menu. Enter or Command-Enter runs it.
A window command runs in the window and is never sent (10). A server command goes up as the person's text, with no
sending bubble and no cue, except `/goal <text>`, whose text goes as a prompt and plays the send cue
(`src/view.cpp:5916-5921`; `src/frame_host.cpp:1793-1794`). Words after a window command that make no sense give one
short line, and the draft stays (`window.star:1119-1124`). Tab completes `/model`, `/effort` and `/select` values. What
each command does: 10.

## 5.8 How a queue builds and drains, and steering

1. Type, Enter: the held bubble appears, dashed. Type, Enter again: a second line joins it. Nothing is sent.
2. Empty Enter: the held bubble goes (send cue). If the AI is idle it starts on it. If it works, the message waits on the
   server, unread, as a queued bubble. Repeat 1-2 to stack more queued bubbles; each is its own bubble, oldest at the top.
3. While the AI works, the next empty Enter is the nudge: the server takes every queued prompt, oldest first, joined by
   `take_queue.join`, into the running turn as one message. To a driver that names `steer` in its hello (every harness
   today) it writes it into the turn, which the AI reads at its next tool boundary, and stops nothing; to any other it
   gives them as the next turn's prompt (AGENTS.md:202; `server.star:53-61`).
4. With nothing unread, the empty Enter is the cosmetic nudge, every press.
5. At a turn's end without a nudge, the server gives the next queued prompt as the next turn; its arrival plays the send
   cue once only if no press already did (`src/frame_host.cpp:676-688`).
6. Command-Enter at any point with a held bubble is the full send: steps 2 and 3 in one press.

A message taken into the running turn stands in the transcript below all the AI's text shown then, and the AI's text
after it flows below it (AGENTS.md:203, Glenn 2026-11-30: "Put it below.").

| key | value | source | configurable |
|---|---|---|---|
| `take_queue.join` | `"\n\n"` | config.json (server fallback the same, `server.star:61`) | `take_queue.join` |

## 5.9 Sounds

Slot names only; values, playback, ducking and the 5 ms cut are in 09. One cue per press, never on repeat.

| Event | Slot | Source |
|---|---|---|
| Enter on text joins the held bubble | `sounds.hold` | `src/view.cpp:5885` |
| a send that goes (Enter release, Command-Enter with no held bubble, a `hold_on_enter`-off send, `/goal <text>`) | `sounds.send` | `:5897-5898`, `:5916-5921` |
| any nudge, real or cosmetic, and the full and force full sends | `sounds.nudge` | `:5781` |
| Command-Delete with something to clear | `sounds.discard` | `:7890-7891` |
| copy or cut of a quote in the prompt | the copy cue (`Chirp copyChirp`, C++ only; 09) | `:6664` |
| a refused send, a server command, Command-Escape, a server echo | nothing | `:5916-5921`; `src/frame_host.cpp:676-688` |

## 5.10 Sketches

Widths are not to scale. `#` is the caret or the state cell; `[...]` a bubble; `[: ... :]` the held bubble's dashes.

Empty, idle:
```
 .---------------------------------------------------------------.
 |  The AI's last reply ...                                      |
 |  #                                     (grey idle cell)       |
 '---------------------------------------------------------------'
 .---------------------------------------------------------------.
 |  #                                                            |
 '---------------------------------------------------------------'
```

Typing, three lines (the box grows up; its foot stays):
```
 |  #                                                            |
 '---------------------------------------------------------------'
 .---------------------------------------------------------------.
 |  First line of what I am writing, which wraps at the box's    |
 |  edge and goes on to a second line, and a **bold** word       |
 |  third line#                                                  |
 '---------------------------------------------------------------'
```

Sending (just pressed; the AI shown at work from the press):
```
 |  The AI's last reply ...                                      |
 |  = = = #= = =                            [ look at this ]     |
 '---------------------------------------------------------------'
 .---------------------------------------------------------------.
 |  #                                                            |
```

Queued x2 while working, and a held bubble under them:
```
 |  ... the AI keeps working                                     |
 |                                    [ first, sent, unread  ]   |
 |                                    [ second, sent, unread ]   |
 |  = = #= = =                        [: held line one       :]  |
 |                                    [: held line two       :]  |
 '---------------------------------------------------------------'
 .---------------------------------------------------------------.
 |  #                                                            |
```

Held, AI idle: as "Sending" above, with the bubble dashed (`[: look at this :]`) and the grey idle cell beside it.

Refused (no session yet; the draft stays):
```
 |  [ No session with ada yet: the prompt is kept. ]             |
 |  #                                                            |
 '---------------------------------------------------------------'
 .---------------------------------------------------------------.
 |  look at this#                                                |
```

Narrow window (all widths shrink with it; the bubble balances to even lines):
```
 .---------------------------.
 |  Reply wraps sooner ...   |
 |  #        [ two even  ]   |
 |           [ lines     ]   |
 '---------------------------'
 .---------------------------.
 |  #                        |
 '---------------------------'
```

## 5.11 Owner rules about the prompt, queue, bubbles and balance

Newest wins; superseded words are left out. Lines are origin/main's AGENTS.md. Rules quoted in full above are listed by
place only.

- LOCKED, Glenn, 2026-12-02: the prompting and sending table and its rules (AGENTS.md:151-186; 5.7), and the queue and
  the nudge (:188-198): "I type text and press enter. if i press enter instead of cmd-enter, it queues."; "at any time i
  can go cmd-enter to send all. or enter (empty) to send the queued up stuff."; "A bubble has two looks only: held
  (orange dashed, marching) and sent."
- Interrupts (:199), Glenn, 2026-12-02: "I should only be able to interrupt, if there are queued up messages ready to
  send, and I have sent them, but the AI has not actually processed them yet." The take (:202), Glenn, 2026-11-30:
  "stop what you are doing and read any queued up prompts that you aren't reading yet". Placement (:203), Glenn,
  2026-11-30: "Put it below." Command-Escape (:200): "always sends a stop to the server, whatever the window shows".
- Undated: "Enter holds the current message in its AI tab. ... Shift-Enter breaks the line. Slash commands run
  directly." (:126); "Escape alone does not stop" (:127); Enter "returns the transcript immediately to its newest
  content" (:472); Command-Shift-Left/Right select to the prompt's ends (:499); "The prompt keeps `#272728`" (:501).
- Nothing around the prompt (:131, owner): "no labels, hints or placeholder text (a tool for experts)".
- Markdown as typed (:134), Glenn, 2026-12-01: "the markers coming back when I edited there is what I had in mind".
  Quotes (:133), Glenn, 2026-11-30/12-01: "a rendered quote that is one unit (can be deleted with del)".
- Kept (:112-113), Glenn, 2026-12-02: "We should not clear draft bubbles basically ever." Command-Delete (rule 8),
  Glenn, 2026-12-03: "obviously if i go cmd-delete the images / files queued up are removed."
- Paste (:282), owner, 2026-11-29: "it should load in background, and i should be able to type past it". Images
  (:283), Glenn, 2026-12-03: "Just make the image the bubble (no grey). rounded edges are good."
- Widths and balance (:503), Glenn, 2026-12-02/03: "The human text bubble is limited to 50%", "Both limits collapse
  when we are on smaller platforms like ipad and phone.", "you should wholistically balance the whole thing."
- Tablet edge (:291), owner, 2026-12-03. Up/Down never switch the account (:371), Glenn, 2026-12-02.
- The caret (scanner_glow.h:232-234; AGENTS.md:212), Glenn, 2026-11-30: "(but have it out of phase, thanks!)".
- Input on the press, never blocked (:180-181, :281), Glenn, 2026-12-02: "the only thing more painful, is a blocking
  where inputs can't be applied."

## Disagreements

1. `prompt_style` C++ fallbacks (`src/window_app.h:64-71`) vs config.json, which the shipped policy supplies: fill
   `0x303030` vs `"#272728"`; width `style::kPromptPercent` `82` (`src/style.h:74`) vs `98`; text_peak `1` vs `1.8`;
   caret_gap `0` vs `2`; caret_offset_y `0` vs `2`; caret_seconds `1.5` vs `1.8`; caret_fall_ratio `0.5` vs `2`.
2. `window.star _prompt_style` fallbacks (`window.star:29`, `:32`): caret_seconds `1.5` and caret_fall_ratio `0.5` vs
   config.json `1.8` and `2` (config.json supplies them).
3. `hold_on_enter` fallback `False` in `window.star:457`, `:609`, `:613`, `:1144` vs config.json `true` (config.json
   supplies `true`).
4. LOCKED table (AGENTS.md:162-174, 2026-12-02) vs code for a draft starting with `/` (`window.star:1144`, `:1165-1168`):
   Enter sends it at once instead of holding it ("text | any | any | Enter | ... it queues | hold sound"); Command-Enter
   with a held bubble queues the command alone with no nudge, the held bubble staying ("any | yes | ... | THE FULL
   SEND"); Command-Shift-Enter does nothing ("any | any | ... | THE FORCE FULL SEND"). AGENTS.md:126 (undated) says
   "Slash commands run directly", which the code follows.
5. Keyboard first: the phone prompt's microphone button (`promptMic`, `src/view.cpp:1745-1760`) has no key.
6. No square edges: two prompt fills are text highlights for which nexus sets no corner radius: the selection (Prax's
   text area; colour set at `src/view.cpp:6700`) and the code fill of inline code past the 64th styled span
   (`PrLayoutHighlight` background, `src/view.cpp:6411-6413`). Their drawn corners are Prax's (Undetermined).
7. "Nothing a person typed is lost silently" (AGENTS.md:112, owner) vs code: the draft of each session a tab is not
   showing lives only in memory (`Mirror::drafts_`, `src/sync/mirror.h:121`, `src/sync/mirror.cpp:94-100`); a quit or
   crash loses it. Only the shown session's draft and the tab's held bubble go to `composers.txt`.
8. Bubbles beside a long bar: v1.0.19 keeps the person's bubbles beside the state row however far the bar reaches (`src/view.cpp:5519-5545`), against Glenn, 2026-12-05 (live): "I guess, maybe if you go past 50% then we need to put the human bubbles above it? That's OK when you do that." The ruling: above the bar once it passes 50% of the row (configurable). Fix in progress.

## Merged, not yet live

- In progress (not merged): The person's bubbles that share the bar's row stay beside it until the bar passes 50% of the row (a configurable share), then move to the line above the bar. v1.0.19 does not do this: the bubbles always stand beside the bar, whatever its length. (Glenn, 2026-12-05 (live): "I guess, maybe if you go past 50% then we need to put the human bubbles above it? That's OK when you do that.")
- Prompt history (PR #996, merged after v1.0.19): in an empty prompt, Up recalls what was sent in this session, newest
  first, Down goes back; no wrap; repeats step on the OS's repeat. Keys `ui_keys.history_previous` / `history_next`,
  switches `ui_flags.prompt_history` / `prompt_history_repeat`, help row `prompt_history` (AGENTS.md:128;
  `routePromptHistory` in origin/main `src/view.cpp`). In v1.0.19 plain Up/Down in an empty prompt do nothing.
- Command-N's opening prompt (PR #996): `ui_text.session_new_prompt` "Let's begin" shows sending on the new page and goes
  first once the session is made; what is entered before then is sent after it, or comes back into the held bubble with
  one line if the create fails (origin/main `src/frame_host.cpp` `queueOpening`, `sendAfterCreate`; AGENTS.md:362-363).
- Command-W (PR #944): a session is "clean" (archived without asking) only with an empty draft, held bubble and queue.

## Not yet configurable

1. Prompt byte limit (`src/view.h:1051`).
2. Paste threshold and the name `pasted.txt` (`src/frame_host.h:273`, `src/frame_host.cpp:2722-2725`).
3. One-line area height and the box padding formula (`src/view.cpp:253-261`).
4. Styled span count (`src/view.cpp:6162`).
5. Hidden marker size (`src/view.cpp:3447-3458`).
6. The prompt's Markdown face table (`src/view.cpp:6678-6685`).
7. Marker hiding itself (on whenever `transcript_style.markdown` is on) and the just-typed exception (`src/view.cpp:6197-6206`).
8. Caret placement rules: thin caret inside text, `caret_gap` only after the last character (`src/view.cpp:6071-6082`).
9. The caret's phase, half a cycle from the scanner (`src/scanner_glow.h:235`).
10. The 0.45 hold cap of the prompt pulse (`window.star:30-31`; `src/view.cpp:5952`).
11. Held bubble join, a line feed (`src/model.cpp:138`); restored text join (`src/model.cpp:153`); kept-draft join `"\n\n"` (`src/tab_order.h:235`).
12. The dash march distance and steps (`src/view.cpp:914`, `:5673`) and the text breath's raised cosine (`:5663-5665`).
13. The order of bubbles at the foot: queued, sending, held (`src/view.cpp:5679-5698`).
14. The state cell sharing the bubbles' row while anything waits (`src/view.cpp:5519-5545`).
15. The person entry's right inset formula (`src/view.cpp:376-381`) and the panel's padding formula (`:367-370`).
16. Every balance constant (`src/view.cpp:3208-3274`) and the cache size (`:3116`).
17. One run per press for Enter, Command-Enter, Command-Shift-Enter (`src/view.cpp:1234-1240`, `:6638-6642`).
18. The key names the policy sees, `"Enter"`, `"Command+Enter"`, `"Command+Shift+Enter"`, whatever `ui_keys` binds (`src/view.cpp:6894-6900`).
19. Shift-Enter as the line break (Prax's text area; `window.star:530`).
20. Follow to the end on Enter only with a draft or held bubble (`src/view.cpp:5739`).
21. The send-cue rule: no cue for commands but `/goal <text>` (`src/view.cpp:5916-5921`; `src/frame_host.cpp:1793-1794`).
22. The local refusals that block a send (`src/frame_host.cpp:1023-1039`).
23. Command-Delete also cancels goal reminders and keeps the server's queue (`src/view.cpp:7882-7896`).
24. Remove-attachment only at the draft's start with nothing selected (`src/view.cpp:6631-6637`).
25. The prompt's focus rules (`src/view.cpp:6822-6827`).
26. The tablet width formula (`src/view.cpp:9731-9735`).
27. The person flash added only when `person_flash_peak` > 1 (`src/view.cpp:5903`, `:5933`).
28. The no-session and upload refusal sentences built in C++ (`src/frame_host.cpp:1786`, `:1917`; words in 02).

## Undetermined

- The kit text area's right-side padding and border inside the box (left is removed by `frameless`); `oneLineArea`
  assumes 4 + 1 points top and bottom. Looked: `src/view.cpp:253-261`, `:1765-1777`; Prax `kit_input.cpp` is not in this
  repository.
- The direction the dashes march (with or against the clock): it depends on the path direction of Prax's
  `prDrawListCornerRect`. Looked: `src/view.cpp:901-920`.
- Whether the held bubble, the emptied prompt and the sending bubble are drawn in the frame of the press or the next.
  The cue and the model change happen on the press; `promptKey` runs while the footer is built, after the transcript in
  the same round (`src/view.cpp:8739-8746`). The tests check the model and the cues, not the frame
  (`tests/window/test_input.cpp:5395-5432`).
- The shape and corners of the text selection fill in the prompt (Prax). Looked: `src/view.cpp:6697-6703`.
- The delay from a cue's request to sound out of the speaker (09). Looked: `src/view.cpp` `chirp` call sites.
- What the server does differently with a Send and a Queue action while the AI works (server side, not the window).
  Looked: `src/frame_host.cpp:1792-1794`.
