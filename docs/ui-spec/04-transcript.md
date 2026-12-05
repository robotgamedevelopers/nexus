# 4. The transcript column

Line numbers: v1.0.19 (tag, commit 8ed00239), the build installed on the owner's machine. Where origin/main has merged a
later change to something described here, a "Merged, not yet live" note says so under the item.

What stands in an AI tab's output area: the AI's replies, the person's messages after sending, notices, the switch,
compaction and out-of-credits bubbles, messages between AIs, tool lines, images, the goal, Markdown, the `/usage` and
`/info` cards, hide mode, find matching, and the window's lone centred lines.

It is vanilla nexus: the shipped defaults. A fork or a person's customization may change any of it.

Owned elsewhere (referenced by key only): the person's message before and while it is sent (held, queued, sending
bubbles, dashed outline, sent flash, bubble-width balancing, the prompt): part 05; the scanner row and state cursor:
06; glyph birth, motion, scrolling: 08; find bar look, cards: 07; key bindings: 10 (and 05 in the prompt); `ui_text.*`
words: 02; `ui_colors.*`, text roles (Body, Strong, Heading, Title, Meta, Mono, BodySmall), fonts, glyphs: 03; sounds: 09.

## 4.0 Terms

- **AI tab**: a tab showing one AI's conversation (a session); its **output area** stands above the prompt.
- **Transcript**: the list of **entries** the server keeps for the session. Each entry has a **kind**: AI (the AI's
  text), Person (what the person sent), Notice (a line from nexus: an answer to a command, a refusal, an account switch,
  a compaction), Bus (a message from another AI) or Tool (one tool call, "<tool>: <summary>").
- **Item**: what the column lays out for one or more entries: an entry, a run of tool entries (a **work group**), or AI
  entries joined into one text.
- **Bubble**: a rounded box around a piece of text. **Caption bubble**: the smaller-padded kind used for notices.
- **Column**: the vertical stack of items. **Panel**: the filled rounded box the column stands in (on by default).
- **Hide mode**: a window-wide setting that leaves out AI-to-AI talk and tool chatter. **Peer talk**: entries the
  server marks as part of a turn another AI started.
- **Tone**: one of four text colours a bubble's text takes: chat, person, notice, status.
- **k**: the window's zoom times its text scale. Every size in points below is multiplied by it.

## 4.1 How the values reach the window

`config.json`'s `transcript_style` goes through `window.star` `_transcript_style` (window.star:44-58), which adds
`scanner_curve`, `scanner_motion` and `reply_measure` when absent, to `readTranscriptStyle` (src/window_app.cpp:351),
which resets every field to the C++ default (`TranscriptStyle`, src/window_app.h:152-266) and reads each key present. A
key in `config.json` wins; an absent key takes the C++ default. A malformed object is refused whole with a reason (window_app.cpp:608-611).
`person_ink` absent means `ink` (window_app.cpp:606-607).

`quote_style` reaches C++ through two decide hooks, `app.quote_width` and `app.quote_marks` (window.star:786-789,
src/view.cpp:3363-3389). A width outside 0 to 12 points is ignored and the C++ default kept (view.cpp:3385-3386).

`ui_style`, `ui_colors`, `ui_text` and `ui_flags` C++ fallbacks are generated from `config.json` at build time
(cmake/ui_defaults.cmake), so those copies cannot disagree.

## 4.2 The column

### What the person sees

One scrolling column of items, newest at the bottom, the prompt under it, inside a dark rounded panel the prompt's
width. The AI's text starts on the panel's left edge (shared with the scanner's first cell and the prompt's text); the
person's messages end on its right edge.

```
 tab strip ----------------------------------------------------------
                     (ui_style.footer_padding)
  +- panel: prompt_style.width % of window, panel_fill, radius ---+
  | (bubble_padding_y)                                             |
  | AI reply text, no box, up to reply_width % ...                 |
  |                                                 (entry_gap)    |
  |                              +- person bubble, fill -------+   |
  |                              | text, at most               |   |
  |                              | person_bubble_max_percent % |   |
  |                              +-----------------------------+   |
  | + caption bubble (notice) +                                    |
  | +-------------------------+                                    |
  | #... scanner row (part 06)                                     |
  +----------------------------------------------------------------+
  +- prompt (part 05) ---------------------------------------------+
```

### Layout

- Panel (`transcript_style.conversation_panel` on): width `prompt_style.width` percent of the window (on a tablet, the
  window less `ui_style.tablet_edge` each side), centred, `ui_style.footer_padding` below the tab strip; fill
  `transcript_style.panel_fill` (else `tab_style.fill`); outline `ui_style.output_border_width` wide in
  `ui_colors.output_border`, drawn inside the edge; corners `transcript_style.radius` (view.cpp:333-347, 525-541).
- Padding inside the panel: top `ui_style.bubble_padding_y`, right `ui_style.bubble_padding_x`, bottom the prompt
  caret's inset, left the prompt's left text inset (border plus `prompt_style.padding_x`) (view.cpp:367-371, 276-283).
- When the content is taller than the area, the panel's top meets the tab strip's divider: its top margin becomes minus
  the border width and its two upper corners become square (view.cpp:340-342, 541, 5170-5181). See Disagreements.
- Panel off: the column is `prompt_style.width` percent wide, centred, `ui_style.column_inset` of padding at the top,
  no fill, no outline (view.cpp:349-358).
- Items stand `ui_style.entry_gap` apart, packed to the bottom (flex end) (view.cpp:646-652).
- AI-side items align left (ReplyRow), person entries align right (Entry) (view.cpp:672-680). In the panel a person
  entry's right margin is the caret's inset less `ui_style.bubble_padding_x`, so its right edge lines up with the
  prompt's caret (view.cpp:377-381).

### Order, top to bottom (view.cpp:5165-5698)

1. The transcript's items.
2. The AI's reply still arriving (when it does not join the last item, section 4.3.1).
3. The "Compacting…" bubble, while the harness compacts.
4. The problem line.
5. The sign-in caption.
6. The cut line.
7. The out-of-credits bubble.
8. The state cursor or scanner row (part 06).
9. The person's prompts the server still queues, then those being sent, then the held prompt (part 05).

When anything of item 9 shows, or the last entry is the person's, the scanner row is taken out of the flow and drawn
under the bubbles (view.cpp:5517-5545; part 06).

### Scrolling and following

The view follows the newest item while it is at the end and holds still when the person has scrolled up
(view.cpp:5195-5199, 2274-2287). Each tab keeps its own scroll place. Only items in sight, plus one screen either side,
are laid out; spacers of the measured height stand for the rest, so a long transcript costs no more per frame
(view.cpp:5206-5215). An AI entry longer than `const:src/view.h:242:piece-entry-bytes` is cut into pieces when it comes
into sight; nothing visible changes. Scroll motion and finger scrolling: part 08.

### Keys (bindings owned by part 10)

| Action | Key path | Owner |
|---|---|---|
| Scroll a page, to oldest, to newest | `transcript_scroll_keys` | 10 |
| Copy the last AI message (or the selected one) | `copy_message_keys` | 10 |
| Step a selection between AI blocks, quote it, drop it | `output_selection_keys`, bound only while an AI selection exists (window.star:1051-1055) | 10 |
| Find in the conversation, next, previous | `find_keys`, `find_bar_keys` | 07, 10 |
| Hide mode on/off | `hide_mode_keys` (window.star:205) | 10 |

An AI selection is started only with the pointer (drag or click in AI text); there is no key that starts one. See
Disagreements.

### Text tones

Each text takes a tone the kit's theme maps to a colour (view.cpp:896-899):

| Tone | Colour key | Used by |
|---|---|---|
| chat | `transcript_style.ink` | AI text, table cells; switch, compaction and credits lines (each re-inked) |
| person | `transcript_style.person_ink` | the person's bubbles |
| notice | `transcript_style.notice_ink` | notices, problem line, sign-in caption, cut line, lone lines |
| status | `transcript_style.status_ink` | tool lines, image waiting lines, dashboard status line |

Selected text in the transcript is backed by `prompt_style.selection` at `ui_style.transcript_selection_opacity`
(view.cpp:4510).

## 4.3 Bubble kinds

Two shared geometries (view.cpp:433-449):
- **Bubble**: padding `ui_style.bubble_padding_y` top and bottom, `ui_style.bubble_padding_x` left and right.
- **Caption**: padding `transcript_style.caption_padding_y` and `caption_padding_x`, at most
  `transcript_style.reply_width` percent of the column wide.

Every bubble's corners are `transcript_style.radius` x k; outlines are drawn inside the rounded edge.

### 4.3.1 The AI's reply

**What it is.** The AI's text (entry kind AI), and the text still arriving.

**What the person sees.** Plain text on the panel, no box, starting on the left edge. Prose wraps at a comfortable line
length; code, tables and images may use the whole reply width.

```
  | ## Heading                                      <- no fill, no padding
  | A paragraph wraps at the measure: the smaller of
  | reply_measure characters and reply_width % of the
  | column.
  |  * list item
  | | quoted text (muted)
  | code block lines keep the full reply width ................
```

**Layout.**
- Width: `transcript_style.reply_width` percent of the column (view.cpp:360-366). No fill, no padding, no radius
  (Part::AssistantMessage has no decoration).
- Prose measure: `min(reply_measure x 0.5 x body size, (column - panel padding) x reply_width / 100 - indent)`, where
  indent is a list gutter or a quote bar (view.cpp:3029-3051). Code blocks, tables and images keep the full reply width.
- The first line is seated on the reply's top edge so the gap above reads as one entry gap (seatReply,
  view.cpp:4325-4351).

**Orphans.** A paragraph whose last line would be one short word (at most `const:src/reply_orphan.h:118:orphan-max-share`
of the line), after a line of two words or more, breaks one word earlier when the pair fits with
`const:src/reply_orphan.h:122:orphan-spare-px` to spare (reply_orphan.h:82-123, view.cpp:4180, 4757-4779). Not applied to
code blocks, to the last paragraph of a reply still arriving, or to a paragraph cut between pieces.

**States.**
- Arriving: drawn after the transcript, one label per paragraph, so only the last paragraph is set again as words
  arrive (view.cpp:5352-5368). A trailing `[` that may start a link is held back until it closes, unless its text passes
  `const:src/chat_markdown.cpp:387:growing-link-text-bound` bytes or a blank line follows (chat_markdown.cpp:385-399). New
  text may be lit brighter (glyph birth, part 08).
- Joined: an AI entry the server marked `continues`, after an AI item with nothing shown between, draws in that item as
  one text (view.cpp:2483-2495); arriving text joins the same way (view.cpp:5345-5348, 5014-5021).
- In hide mode, AI text after AI text with only hidden entries between stands as a continuation: its top margin is
  `-(ui_style.entry_gap - ui_style.line_pitch)`, so the two read as one reply with a paragraph's gap (view.cpp:385-389,
  2497-2500, 5356-5368).

**Edge cases.** Empty reply: an empty block, the entry gap still around it (view.cpp:4597-4600). A word or URL longer
than a line breaks inside itself (view.cpp:5207-5209). Long code, huge tables, many images: 4.4. Narrow window: every
width is a share of the column, itself a share of the window; text rewraps, nothing scrolls sideways; no minimum width.

**Keys.** Double-click quotes a whole AI block into the prompt (chat_selection.cpp:260-282). Copy with `copy_message_keys`.
Selecting and quoting by key needs a pointer-made selection first (section 4.2, Keys).

### 4.3.2 The person's message (after sending)

**What it is.** A Person entry: what the person sent, as the transcript keeps it.

**What the person sees.** A dark rounded bubble on the right, text in white, its width balanced so the lines are even.

```
  +------------------------------+
  | (bubble_padding_y)           |
  | text in person_ink, lines    |
  | balanced, at most            |
  | person_bubble_max_percent %  |
  +------------------------------+ <- right edge = caret inset
```

**Layout.** Bubble geometry; at most `ui_style.person_bubble_max_percent` percent of the column wide, then narrowed by
part 05's balancing (view.cpp:433-441, 5040-5043, 3279-3289); fill `transcript_style.fill`; corners
`transcript_style.radius`; text Body role (Strong when `transcript_style.person_bold`) in `transcript_style.person_ink`.
A message whose whole text is a key of `transcript_style.message_inks` takes that colour (view.cpp:4466-4472). With
`transcript_style.sent_outline_width` above 0 an outline in `transcript_style.sent_outline_ink` is drawn inside the edge;
the shipped width draws none (view.cpp:570-575). Markdown is drawn with the person's line feeds kept.

**Pictures.** Images the person sent stand above the text bubble in the same entry, each its own picture (section
4.4.9). A message of images alone has no text bubble (view.cpp:5036-5045).

**States.** Before it is an entry (held, queued, sending) and the brief brighter flash after Enter: part 05.

**Keys.** Double-click quotes the paragraph's text. No key path (section 4.2).

Merged after v1.0.19; may be live by client hot reload (cannot tell): PR #1005 (7bb1eccb) empties
`transcript_style.message_inks`; v1.0.19's `config.json` holds one stray key there, a long prompt text.

### 4.3.3 Notice

**What it is.** A Notice entry that is not a switch or a compaction: an answer to a command, a refusal, a driver
message the server classed as shown.

**What the person sees.** A small dark rounded bubble on the left, white text.

```
  +- caption: caption_padding_y / caption_padding_x -+
  | Notice text, Markdown, line feeds kept           |
  | [Details]                                        |  <- only with technical detail
  +--------------------------------------------------+
```

**Layout.** Caption geometry; fill `transcript_style.fill`; left edge; notice tone in `transcript_style.notice_ink`
(view.cpp:442-449, 563-576, 4463-4465).

**States.**
- With technical detail (`Entry::detailStart`): the plain sentence, then a kit button `ui_text.show_details`; pressed,
  the whole text and `ui_text.hide_details`. Open state is per tab and entry, not kept across launches
  (view.cpp:1986-2008).
- A notice carrying an account email that is not a switch line draws as one Body label in the status tone
  (view.cpp:4901-4911). `transcript_style.switch_email_ink` is read only in a branch of `switchLabel` that no entry
  reaches (such text would be a switch line).
- Hidden: section 4.6.

**Keys.** The Details button has no key binding; whether the kit's focus traversal reaches it is Undetermined. See
Disagreements. Quote by double-click only.

Owner's newest ruling (Glenn, 2026-12-04): "remove arll these, log only.", "I'm talking only about what i see.": the
server writes nothing of its own into a conversation. v1.0.19's server still writes some (`/compact`'s answer,
"Stopped.", sign-in and goal lines), shown as notices. Merged, not yet live: PR #1005 (c5f51233, a61c0a16) makes each a
server log line, never an entry.

### 4.3.4 Problem line

**What it is.** The window's own one-line answer under the transcript (`view.problem`): why a prompt was not sent, a
command's local answer, a link or upload failure.

**Looks like** a notice: caption geometry, notice tone (view.cpp:5389-5391). Several notices from one key press are
joined with line feeds (view.cpp:5937-5944).

**Ends** on the person's next key down in an AI tab that is not a modifier alone, before the key is handled, so a
notice the key itself writes still shows (frame_host.cpp:2526-2535). Code comment: "Glenn, 2026-12-01: notices never
stick".

Merged, not yet live: PR #998 (7b8bae13) adds a refused live settings edit as a problem line (`ui_text.policy_refused`);
PR #944 adds "This tab shows no session that can be archived." as a problem line.

### 4.3.5 Sign-in caption

While no sign-in card shows, the selected session's sign-in feedback, if any, is one more notice-look caption
(view.cpp:5392-5395). It ends on the person's next key in the tab (frame_host.cpp:2533).

Merged, not yet live: PR #1005 (7bb1eccb) removes the window's own sign-in progress captions ("Signing in to …" and
three more); failures still say why.

### 4.3.6 Cut line

When pasted or quoted text was cut to fit `const:src/view.h:1051:prompt-bytes` (when this happens: part 05), one caption
on the tab it was cut on, Body role, notice tone, words `ui_text.cut_prompt` with `{omitted}` and `{given}` in bytes,
digits grouped by threes with `const:src/view.cpp:9018:cut-number-group-separator` (view.cpp:5398-5400, 9012-9048). The
transcript scrolls to its end to show it (view.cpp:5191-5203).

### 4.3.7 Account-switch bubble

**What it is.** The server's notice that the session's account changed, automatically or by the person.

**What the person sees.** A light blue rounded bubble on the left with one bold white line, "Switched to <email>" (the
account's name where no email is configured).

```
  +-----------------------------------+  fill ui_colors.switch_fill
  | Switched to someone@example.com   |  Strong, ui_colors.switch_ink
  +-----------------------------------+  outline ui_colors.switch_outline, credits_outline_width
```

**Layout.** Caption geometry; fill `ui_colors.switch_fill`; outline `ui_style.credits_outline_width` in
`ui_colors.switch_outline` inside the edge; one line, Strong role, `ui_colors.switch_ink` (view.cpp:588-597,
4989-4992). The words are cut from the entry's text at the end of the email (`switchLine`, src/model.h:53-58), so a
label in parentheses after the email is not drawn.

**States.** Always shown, in hide mode too, whatever `show_notices` or `hidden_notice_fragments` say (view.cpp:3884). A run
of switches with nothing shown between them is one bubble, the latest (view.cpp:2527-2545). It is an event and stays in
the history where it happened.

Owner (AGENTS.md, Glenn, 2026-11-30): "light blue, bold white text", "Switched to <account email>"; 2026-12-01: "just a
status notification that replaces the previous one".

### 4.3.8 Compaction bubble

**What it is.** The harness compacting the AI's context. While it runs, one bubble at the foot reads "Compacting…";
when it ends, an entry the server marked `compaction` stays in the history reading "Compacted".

**What the person sees.** The same light blue bubble shape as the switch, one bold white line.

**Layout.** Caption geometry; fill `transcript_style.compaction.fill`; outline `ui_style.credits_outline_width` in
`transcript_style.compaction.outline`; one line, Strong role, `transcript_style.compaction.ink`; words
`transcript_style.compaction.running` or `.done` (view.cpp:598-607, 4980-4988, 5379-5387). Colours accept "oklch(L C H)"
or "#rrggbb"; words are 1 to 64 bytes, one line (window_app.cpp:461-485).

**States.** Two compactions in a row are one bubble. When a compaction entry is the last item and the harness compacts
again, that bubble's words become `running` instead of a second bubble (view.cpp:2537-2545, 4983-4985, 5380-5385).
Shown in hide mode (`hideModeKeeps`, src/view.h:295-297). In v1.0.19 nexus's own `/compact` answers with this bubble
(AGENTS.md "A harness's compaction"); merged, not yet live: PR #1005 makes `/compact` write nothing into the
conversation.

Owner's newest ruling (Glenn, 2026-12-04): "the same light blue color with white text", "not green". Shipped values and C++ defaults (window_app.h:254-262)
both give the switch bubble's light blue and white: live matches the ruling.

### 4.3.9 Out-of-credits bubble

**What it is.** The session's state while its account is out of credits: never an entry, drawn at the foot in both
modes, never stacked, gone when credits return or the account changes (view.cpp:5401-5415, credits_bubble.h:1-26).

**What the person sees.** A dark red rounded bubble on the left, outlined thin in brighter red, up to three lines.

```
  +-----------------------------------------+  fill ui_colors.credits_fill
  | Out of credits                          |  Strong   (ui_text.credits_out)
  | someone@example.com                     |  Body     (only when the server named it)
  | Resets at Mon 1 Dec, 4:00 AM            |  Body     (only when the harness gave a time)
  +-----------------------------------------+  outline ui_colors.credits_outline
```

**Layout.** Caption geometry, left edge; fill `ui_colors.credits_fill`; outline `ui_style.credits_outline_width` in
`ui_colors.credits_outline` inside the edge (view.cpp:577-587); lines in `ui_colors.credits_ink`: `ui_text.credits_out`
(Strong), the account's email else its name (Body), `ui_text.credits_resets_at` in local time with the `clock` names
(Body) (view.cpp:5405-5415, credits_bubble.h:45-52). No state cursor is drawn while out (part 06).

Owner's newest ruling (AGENTS.md "Out of credits is a status display", Glenn, 2026-11-30): "that's not output, it's a
status display.", "Please make the email address the second line in the middle, not bold." The code follows it.

### 4.3.10 Message from another AI (bus message)

**What it is.** A Bus entry: the sender, a line feed, the body.

**What the person sees.** A dark rounded bubble on the left, "message from <sender>" above the body, all light blue,
never folded.

```
  +------------------------------------------+
  | message from rowan          (Meta role)  |  all text in transcript_style.bus_ink
  | Body text, Markdown, line feeds kept.    |
  +------------------------------------------+  at most bubble_max_percent %
```

**Layout.** Bubble geometry, at most `ui_style.bubble_max_percent` percent wide, fill `transcript_style.fill`, left
edge (view.cpp:433-441, 4941-4958). First line `ui_text.bus_label` with `{sender}`, Meta role; then the body, every run
including links in `transcript_style.bus_ink` (view.cpp:4798-4801). Hidden in hide mode by the shipped
`hide_mode.kinds` (section 4.6).

Owner (Glenn, 2026-11-29): "I would like AI messages sent between them just to show up in full." and "You can keep them
all in blue text now."

### 4.3.11 Tool lines and the work group

**What it is.** Tool entries, one per tool call. Consecutive tool entries are one item, a work group
(view.cpp:2504-2511).

**What the person sees.** A dark rounded box on the left with the latest few calls, one short monospace line each, cut
at the edge with no ellipsis ("Read config.json", "$ make").

```
  +- caption padding, at most reply_width % -------------+
  | $ git status                                          |  Mono role, command_ink
  | Read view.cpp                                         |  tool_gap between lines
  | Edit window_app.h  (a long line is cut at the edge w  |  no wrap, no mark
  +-------------------------------------------------------+
```

**Layout.** Fill `transcript_style.fill`, corners `transcript_style.radius`, caption padding, at most
`transcript_style.reply_width` wide, aligned start; lines `transcript_style.tool_gap` apart; Mono role
(`ui_style.tool_size`, `ui_style.tool_pitch`) (view.cpp:480-491, 563-576, 703-708).
- Lines shown: the latest `transcript_style.work_lines`, clamped 1 to 20 (view.cpp:5091-5094).
- Each line is one line, cut at the last whole character that fits the room: the reply share less padding, the chevron
  and `const:src/view.cpp:5078:tool-line-slack-px`; no ellipsis (view.cpp:5074-5085, 5112-5121).
- Label (view.cpp:5096-5108, 156-167): a `transcript_style.tool_previews` entry gives a fixed label in which
  `{filename}` is the path's last part, `{tail_file}` the file a `tail` command reads, `{selection}` the text after
  "select:"; else a `transcript_style.tool_prompts` entry replaces "<tool>: " with its prefix; else the raw text.
- Colour (view.cpp:5124-5127): `transcript_style.tool_inks[tool]`; else for Read `read_path_ink`, then `link_ink`, then
  `tab_style.selected_fill`; else `transcript_style.command_ink`; with no command ink, `ink` for a tool with a prompt and
  `status_ink` otherwise. With the shipped values every line is light blue.
- http(s) links in a line are drawn in the link colour and open on a press (view.cpp:5133-5162).
- Chevron: with `transcript_style.tool_chevron` on, an icon `tool_chevron_size` wide in `tool_chevron_ink` at the top
  left, the text inset by size plus `tool_chevron_gap` (view.cpp:487-489, 5058-5071). Shipped off.
- Always hidden: lines starting with a `transcript_style.hidden_tool_prefixes` entry. Hidden in hide mode (section
  4.6).

**Keys.** A click opens nothing; a double-click on any line quotes every line of the group (view.cpp:5052-5055). No key
path. Owner (AGENTS.md, Glenn, 2026-11-30): "I did not ask for or want a popup."

### 4.3.12 Goal overlay

**What it is.** The active goal of the shown AI tab's session (`view.goal`), only on AI tabs, in both modes.

**What the person sees.** A small box fixed near the top of the output area, centred, the goal's text bold, outlined
in the caret's lamp colour with its glow; the transcript scrolls under it; it takes no pointer input.

```
  +=== goal_outline_width, caret lamp + glow ===+
  |  Finish the release notes and ship v1.0.20  |  bold, goal_ink, centred
  +=============================================+  radius prompt_style.radius
```

**Layout.** Top `ui_style.footer_padding` below the panel's resting top, the same place when the panel is flush
(view.cpp:6516-6522); padding `transcript_style.goal_padding`; outline `transcript_style.goal_outline_width`; corners
`prompt_style.radius`; fill `transcript_style.goal_fill`, else the panel's fill, else `ui_colors.background` with the
panel off (view.cpp:6540-6556); text Body size and line height at `ui_style.bold_weight` in `transcript_style.goal_ink`
(view.cpp:6563-6577). At most `goal_max_width_fraction` of the area wide and `goal_max_height_fraction` tall; a longer
goal is cut to the longest start that fits and ended with `const:src/view.cpp:6601:goal-ellipsis` (view.cpp:6580-6605).
Stacking: over the bubbles, under popups and cards (view.cpp:6497-6504).

**Keys.** None needed: it is a display; `/goal` answers the whole text.

## 4.4 Markdown

`transcript_style.markdown` (C++ default on). Off, every message is one plain label (view.cpp:4524-4527). On, text is
parsed with task lists, tables and autolinks; raw HTML is escaped; link destinations are the parser's safe set
(chat_markdown.cpp:162-172). The person's text, notices and bus messages keep their line feeds; the AI's soft breaks
become spaces (chat_markdown.cpp:122-124, view.cpp:4597). A message that parses to one plain paragraph is one label
(view.cpp:4575-4580).

Blocks stand one `ui_style.line_pitch` apart (view.cpp:717-721), except: after a heading, or a paragraph that is all
bold, the gap is `transcript_style.heading_gap_lines` line pitches; a plain paragraph leading into a list,
`transcript_style.lead_gap_lines` (chat_markdown.cpp:300-320, view.cpp:4641-4654). Owner (window_app.h:241-244, Glenn,
2026-12-03): "I dislike the big spaces between the headings and the bulleted lists".

### 4.4.1 Headings and emphasis

Level 1 uses the Title role, levels 2 to 6 the Heading role (chat_markdown.cpp:48-49). Emphasis is italic at the weight
of the text around it; strong is the Strong role; strong emphasis is bold italic (view.cpp:4812-4816). A thematic break
is drawn as the text `const:src/chat_markdown.cpp:77:thematic-break` (glyph: part 03).

### 4.4.2 Inline code

```
  some text + code + more text      chip: code_fill, radius code_radius, padding code_padding at each side
```

The monospace family at the Mono size plus `transcript_style.code_size_offset`, line height `ui_style.code_line_height`
times its size, padded `transcript_style.code_padding` left and right; with `transcript_style.code_background` on,
filled `transcript_style.code_fill` with corners `transcript_style.code_radius` (view.cpp:3464-3497). Colour
`transcript_style.code_ink` where set, else the text's own (view.cpp:4799).

### 4.4.3 Code blocks

Mono role, no fill, no box. Each line's leading spaces and tabs are one span that does not wrap; a line too long for the
width wraps inside its code under a hanging indent of `const:src/view.cpp:895:code-hanging-indent-em` body em
(view.cpp:4825-4880). Code blocks keep the full reply width; the prose measure does not apply (view.cpp:4883-4886). No
horizontal scrolling.

```
  for (int i = 0; i < n; ++i) { do_something_with_a_very_long_name(i,
      argument_two); }                    <- wrapped part, hanging indent
```

### 4.4.4 Quotes

A quote is a row: a thin bar, then the quoted paragraphs; no box, fill or outline (view.cpp:3514-3534). The prompt draws
quotes the same way.

```
  | quoted text in the prompt's ink, muted,
  | lines a little closer than body lines
```

- Bar: `quote_style.outline_width` times k (at least 1 px) wide, round ends (radius half its width), in
  `transcript_style.link_ink`, else `tab_style.selected_fill` (view.cpp:3503-3511).
- Gap from bar to text: the larger of the bar width and half of (`prompt_style.padding_x` less the bar width).
- Text: Body role at the regular weight, `prompt_style.ink` at `ui_style.prompt_markup_opacity`; lines
  `ui_style.quote_line_pitch` times the font size apart; paragraphs inside `list_item_gap_lines` line pitches apart
  (view.cpp:3399-3408, 4700-4704, 4803-4808).
- Space: one `ui_style.bubble_padding_y` from what stands above and below; in a person's bubble a quote at its top or
  bottom edge stands as far from that edge as a body line does (view.cpp:3537-3561).
- Marks: with `quote_style.show_marks` on, opening and closing marks in the Heading role and link colour
  (view.cpp:4695-4698, 4868). Shipped off.

### 4.4.5 Lists

An item is a row: its marker in a fixed gutter, then its text. Markers: "N." for ordered items, the bullet glyph
otherwise, plus a task box glyph for task items (chat_markdown.cpp:91-103; glyphs: part 03). Indent from the reply's
edge: body em x (`ui_style.list_column_em` x the ancestors' marker columns + (depth - 1) x
`transcript_style.list_gap_em`); gutter: body em x (`list_column_em` x the marker's columns + `list_gap_em`). Items
stand `transcript_style.list_item_gap_lines` line pitches apart (view.cpp:4713-4727). The marker is outside the text's
selection (view.cpp:4893-4895).

### 4.4.6 Tables

```
  +-----------+----------+   header row: code_fill, Strong
  | Name      |    Value |   rules: output_border_width in prompt_style.border
  +-----------+----------+   cell padding: caption_padding_y / caption_padding_x
  | alpha     |       12 |   corners: square (see Disagreements)
  +-----------+----------+
```

- Layout: automatic table layout, at most the reply's width, on the start edge (view.cpp:3751-3765). Cells padded
  `transcript_style.caption_padding_y` / `caption_padding_x`; rules `ui_style.output_border_width` in
  `prompt_style.border` on the outer edges and between cells (view.cpp:3771-3773, 3835-3845). No corner radius on the
  table, its cells or the header fill.
- Header row: filled `transcript_style.code_fill`; text Strong (code MonoStrong) (view.cpp:3838, 3858-3860).
- Cells: chat tone in `transcript_style.ink`, links in the link colour; alignment from the Markdown (`:---:` centre,
  `---:` end) (chat_markdown.cpp:114-118).
- Too wide: words break only in the columns that must for the table to fit, the column with the longest word first
  (view.cpp:3565-3596). The table never runs past the reply's edge and never scrolls sideways.
- Huge: a long reply is cut into pieces; a table cut between pieces keeps the whole table's column widths through two
  unseen sizing rows (view.cpp:3741-3830).
- iOS and Android (`NEXUS_PROCESSES` 0): an AI reply holding a table stretches to the column's full width and its tables
  stand outside the prose measure (view.cpp:4582-4596).
- Keys: a double-click in a cell quotes that cell alone (view.cpp:3850-3853). No key path.

### 4.4.7 Links

Only `http://` and `https://` destinations become links, written out, autolinked (including `www.`) or through an entity
(chat_markdown.cpp:127-136, 234-239). Any other scheme (`file:`, `mailto:`, a relative path) is drawn as its text. A link
is drawn in `transcript_style.link_ink`, else `tab_style.selected_fill`; in a bus message in `bus_ink`. A press and release
on the same link, without moving more than `const:src/chat_selection.cpp:282:link-press-slop` px and with nothing
selected, opens it in the browser (chat_selection.cpp:259, 282-288). No key opens a link. See Disagreements.

### 4.4.8 Images in an AI reply

`![alt](/absolute/path)` is its own paragraph (chat_markdown.cpp:137-150). In an AI reply the window asks the server for
the file and draws it:
- At most `const:src/reply_images.h:56:images-per-reply` per reply, counted across its pieces; past it one line
  `ui_text.image_more` and nothing more (view.cpp:2966-2978).
- As wide as the reply's share of the column where its pixels allow, never wider than its own pixels at the display's
  ratio, ratio kept, at most `const:src/view.cpp:3022:reply-image-max-height` tall (view.cpp:3014-3027). Left aligned. No
  fill, no padding, no outline; corners `transcript_style.radius` capped at
  `const:src/view.cpp:1627:image-corner-cap` (view.cpp:1624-1628, 3290-3300). Owner (Glenn,
  2026-12-03): "Just make the image the bubble (no grey). rounded edges are good."
- While loading: an empty box of its final size, so nothing moves when it arrives.
- Otherwise one stand-in line, BodySmall role, wrapping, selectable (view.cpp:2963-2994):

| State | Words | Tone |
|---|---|---|
| reply already showed the maximum | `ui_text.image_more` (once, with `{count}`) | notice |
| tab has no session | `ui_text.image_no_session` | notice |
| asking the server | `ui_text.image_waiting` | status |
| server refused | `ui_text.image_not_shown` with the server's reason | notice |
| did not decode | `ui_text.image_not_shown` with `ui_text.image_undecodable` | notice |

`{image}` is the path, or `ui_text.image_named` when the image has alt text. In anything but an AI reply the image is
words: `const:src/view.cpp:4669:non-AI-image-text`, Body role (view.cpp:4665-4672). `![alt](https://…)` or any other
destination is the alt text followed by " (url)" (chat_markdown.cpp:151-153).

### 4.4.9 Pictures the person sent

Images the person pasted and sent stand in the message's entry above its text bubble, right aligned, each its own
picture, `ui_style.footer_padding` apart and above the text; as wide as a person bubble at its widest where the pixels
allow, ratio kept, height cap and corners as in 4.4.8 (view.cpp:3325-3362, 1622). The window keeps the last
`const:src/view.h:557:sent-pictures-kept` such pictures (view.cpp:9750-9754); an older message shows its marker text
instead. How they get there: part 05.

## 4.5 Data cards

The window recognises three kinds of answer by their text and draws them as cards (view.cpp:62-72, 4451-4462,
4529-4574). For a usage answer the entry's box gets bubble padding and the Bubble fill and corners, so an AI reply that
is a usage answer has a box it otherwise lacks; its blocks stand `ui_style.bubble_padding_y` apart (view.cpp:4597-4600).

### 4.5.1 /usage cost report

- Trigger: an AI or notice text whose first non-blank text starts "Total cost:" and holds "Total duration (API):" (older
  harness output), or an AI reply that directly follows the person's `/usage` (tool lines between are skipped).
- Layout (view.cpp:74-118): heading `const:src/view.cpp:76:usage-cost-heading` (Heading role). Each "name: value" line is
  a block: the name Strong, `const:src/view.cpp:111:usage-cost-name-gap`, the value Body. Names are relabelled
  `usage-relabel-api`, `usage-relabel-wall`, `usage-relabel-changes` (view.cpp:100-102). After "Usage by model:" a block
  `const:src/view.cpp:85:usage-cost-models` (Strong), then each model its own block: the name Strong, its price moved
  after it behind `const:src/view.cpp:107:usage-price-separator`, a line feed, the rest BodySmall. "Prompt cache" lines
  are laid out like model lines.

### 4.5.2 /usage subscription grid

- Trigger: a notice starting "**Usage**" and a line feed whose every other line is "<name> <balance>" ending in "% left"
  or " unavailable" (view.cpp:4529-4553). Any other line: plain Markdown instead.
- Layout (view.cpp:4553-4563): `const:src/view.cpp:4554:usage-grid-title` Strong; two columns
  `transcript_style.caption_padding_x` apart, names start-aligned, balances end-aligned, Body. Footer
  `const:src/view.cpp:4534:usage-grid-footer` (without its line feed) when the text ends with it, or when it ends with
  `const:src/view.cpp:4535:usage-grid-legacy-footer` and some balance is "0% left".
- A notice starting "**Subscription usage**" gets the usage box and is drawn as Markdown.

### 4.5.3 /info card

- Trigger: a notice starting "**Session info**" that parses as sections: "**Title**" opens a section; "- **Label:** value"
  is a labelled row; any other line or "- value" an unlabelled row; the first section must be "Session info" with at
  least one row (chat_markdown.cpp:322-351). Otherwise plain Markdown.
- Layout (view.cpp:4353-4444): each section's title Strong in `notice_ink`; sections one `ui_style.line_pitch` apart;
  rows start `heading_gap_lines` line pitches under the title. A labelled section is a borderless two-column table:
  labels Body in `notice_ink` at `ui_style.prompt_markup_opacity`, values one body em to their right; rows
  `list_item_gap_lines` line pitches apart. A section of values alone is one column. Values are inline Markdown: code in
  the monospace face with no chip, links in the link colour. The card is as wide as its content.

## 4.6 Visibility and hide mode

### 4.6.1 Always left out

- A tool line starting with any `transcript_style.hidden_tool_prefixes` entry; every tool line when
  `transcript_style.show_tools` is off (view.cpp:3884-3886).
- A notice containing any `transcript_style.hidden_notice_fragments` entry; every notice when
  `transcript_style.show_notices` is off (window_app.h:188-193). Limits: at most 32 strings of 1 to 256 bytes
  (window_app.cpp:387-395).
- Never a switch notice (view.cpp:3884).
- A failure of an AI's session is never an entry (Glenn, 2026-11-29: "Hide these.").

### 4.6.2 Hide mode

**What it is.** One setting for every AI tab at once that leaves out AI-to-AI talk and tool chatter.

**Keys.** `hide_mode_keys` (part 10) and the phone menu's row (part 10) (view.cpp:2303-2333).

**Default.** On when nothing is saved or the saved file cannot be read (`const:src/tab_order.cpp:645:hide-mode-default`).
Kept across launches in `hide-mode.txt` in the window's home: `const:src/tab_order.cpp:193:hide-mode-file-header`, then
"hide" or "show" (tab_order.cpp:616-663).

**Hidden in hide mode** (window_app.h:200-213, view.h:295-297): entries whose kind is in
`transcript_style.hide_mode.kinds` ("tool", "bus" or "notice"; "ai" and "person" are refused) and notices containing a
`transcript_style.hide_mode.notice_fragments` entry.

**Kept in hide mode** whatever `kinds` says: the AI's text, the person's messages, any entry the server marked `answer`,
compaction entries, switch notices. The out-of-credits bubble, "Compacting…", the problem line, the sign-in caption and
the cut line are not entries and show in both modes.

**Peer talk** (`transcript_style.hide_mode.peer_talk` "fold"): entries marked `peer` show nothing: no line, no count, no
gap (view.cpp:2469-2482, src/peer_talk.h:1-29). The exception is the AI's text that ends a peer turn with a question (its
last non-blank line ends with "?" or a full-width question mark, src/sync/attention.h:50-52), shown as the AI's text once
the turn is over; until that is known, nothing after it is laid out. Peer text still arriving never draws
(view.cpp:5360-5364). "show" draws peer talk as any entry.

**On toggle** each scrolled-up AI tab stays on the entry at its top, as far into it as it was; if that entry is now
hidden, on the first shown entry after it; at the end it stays at the end (view.cpp:2303-2333). The change draws with no
flicker; the find count is recounted.

Owner (AGENTS.md, Glenn, 2026-11-30): "Make hide the default.", "It's meant to hide AI to AI talk and chatter";
2026-12-02: "i don't need or want to see 3 messages with stella".

## 4.7 Find: what matches

The find bar (look and keys: part 07) opens only on AI tabs (view.cpp:4084-4095).
- Searched per entry (view.cpp:3900-3928): nothing for an entry left out in the current mode; for a bus message its
  `ui_text.bus_label` line and its body; for a tool line, or with Markdown off, the raw text; otherwise each parsed
  paragraph's list marker, table cells' runs and runs, without the quote bar.
- Matching (transcript_find.cpp:9, 25-39): bytes compared, case folded for ASCII A to Z only; matches do not overlap; an
  empty query matches nothing. The query is cut at `const:src/transcript_find.h:40:kMaxQueryBytes` on a character
  boundary (transcript_find.cpp:41-46). Counting stops at `const:src/transcript_find.h:41:kMaxMatches`; the count then
  says "at least".
- A new query starts on the newest match (transcript_find.cpp:139-141). Next goes newer and wraps from newest to oldest;
  previous goes older and wraps the other way (transcript_find.cpp:157-167).
- When the transcript changes, the cursor stays on its match; if gone, on the next later match, else the newest
  (transcript_find.cpp:142-152).
- Counting is spread over frames, `const:src/view.h:287:kFindUnitBytes` of entries a frame, newest first
  (view.cpp:4067-4080).
- Showing: matches in laid-out items are backed `ui_colors.find_match`, the current one `ui_colors.find_current`
  (view.cpp:3973-4013). When the current match's item is out of view, the view scrolls so the item's top sits
  `const:src/view.cpp:5320:find-reveal-fraction` down, then reveals its line (view.cpp:5296-5324).

## 4.8 Whole-window lone lines

One short line centred across and down the whole window (not the area under the strip), in a layer with no dim
(view.cpp:8143-8166; owner, 2026-11-29: "IT IS NOT VERTICALLY CENTERED"). Except `connecting`, each is a caption bubble
(fill `transcript_style.fill`, caption padding, radius) holding centred Body text (view.cpp:981-984).

| Line | When | Words, look | Tone |
|---|---|---|---|
| `connecting` | the sprint tab has no page and the window still connects | `ui_text.connecting_label`, Title role at `ui_style.connecting_text_size`, line height `ui_style.display_line_height`, `ui_colors.connecting_ink` pulsing with the caret (part 08), no bubble (view.cpp:2402-2407) | notice |
| `dashboard_failed` | the sprint tab has no page | `ui_text.dashboard_failed` if the load failed, else `ui_text.dashboard_unavailable` (view.cpp:2404-2412) | notice |
| `dashboard_status` | under `dashboard_failed` while the link has a status | centred at `const:src/view.cpp:8153:lone-line-second-offset`, `lone-line-second-height` tall, BodySmall, the link's status (view.cpp:2413-2416) | status |
| `terminal_problem` | a terminal tab whose shell cannot run (Windows without WSL2) | the terminal's problem (view.cpp:2371-2375) | notice |
| `no_tabs` | the window has no tabs and no refusal card shows | `view.notice` (view.cpp:5183-5189) | status |

Merged, not yet live: PR #1005 (7bb1eccb) draws no status for a quiet but connected link ("No contact with <host> for N
s"); the Disconnected card says it.

## 4.9 Platforms

- macOS, Linux, Windows: as above. `terminal_problem` arises on Windows without WSL2.
- iOS and Android: with `ui_flags.mobile_full_width_replies` on (shipped), `transcript_style.reply_width` and
  `ui_style.person_bubble_max_percent` both become 100 (view.cpp:8929-8938, main_ios.cpp:452, main_android.cpp:629):
  replies and person bubbles take the column's whole width; balancing still applies. Tables in AI replies stretch edge
  to edge (4.4.6). Touch: a finger's drag scrolls and selects nothing (chat_selection.h:75; part 08).

## 4.10 Value tables

Configurable "yes": a fork or a person sets the row's key in the client policy (`config.json` or a profile); the value
is the shipped default. "not yet": not yet configurable; the source column names the C++ that holds it.

### transcript_style (config.json)

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.fill` | "#252525" | config.json | yes |
| `transcript_style.ink` | "#ffffff" | config.json | yes |
| `transcript_style.person_ink` | "#ffffff" | config.json | yes |
| `transcript_style.notice_ink` | "#ffffff" | config.json | yes |
| `transcript_style.status_ink` | "#d8d8d8" | config.json | yes |
| `transcript_style.bus_ink` | "#86c5ff" | config.json | yes |
| `transcript_style.command_ink` | "#86c5ff" | config.json | yes |
| `transcript_style.switch_email_ink` | "#86c5ff" | config.json | yes (no entry reaches it, 4.3.3) |
| `transcript_style.panel_fill` | "#15171b" | config.json | yes |
| `transcript_style.radius` | 25.2 | config.json | yes (0 to 64) |
| `transcript_style.message_inks` | {one stray prompt text: "#86c5ff"} | config.json | yes |
| `transcript_style.person_bold` | false | config.json | yes |
| `transcript_style.sent_outline_width` | 0 | config.json | yes |
| `transcript_style.caption_padding_x` | 14.98 | config.json | yes |
| `transcript_style.caption_padding_y` | 8.4 | config.json | yes |
| `transcript_style.code_background` | true | config.json | yes |
| `transcript_style.code_fill` | "#303030" | config.json | yes |
| `transcript_style.code_padding` | 6 | config.json | yes |
| `transcript_style.code_radius` | 7 | config.json | yes |
| `transcript_style.code_size_offset` | 2 | config.json | yes |
| `transcript_style.list_gap_em` | 0.4 | config.json | yes |
| `transcript_style.list_item_gap_lines` | 0.25 | config.json | yes |
| `transcript_style.heading_gap_lines` | 0.3 | config.json | yes |
| `transcript_style.lead_gap_lines` | 0.5 | config.json | yes |
| `transcript_style.show_notices` | true | config.json | yes |
| `transcript_style.show_tools` | true | config.json | yes |
| `transcript_style.hidden_tool_prefixes` | ["Agent:", "SendMessage:", "mcp__nexus__nexus_bus_send:", "nexus_bus_send:"] | config.json | yes |
| `transcript_style.hidden_notice_fragments` | ["'s sign-in was not finished in 10 minutes:", " was signed in in the browser", "Signed in to ", "Signed out of ", "The previous harness session belongs to a different account.", "The previous harness session has no recorded account."] | config.json | yes |
| `transcript_style.hide_mode.kinds` | ["tool", "bus"] | config.json | yes |
| `transcript_style.hide_mode.notice_fragments` | [] | config.json | yes |
| `transcript_style.hide_mode.peer_talk` | "fold" | config.json | yes ("fold" or "show") |
| `transcript_style.compaction.done` | (value in 02-words-a.md) | config.json | yes |
| `transcript_style.compaction.running` | (value in 02-words-a.md) | config.json | yes |
| `transcript_style.compaction.fill` | "#1479b0" | config.json | yes |
| `transcript_style.compaction.outline` | "#5cb4ef" | config.json | yes |
| `transcript_style.compaction.ink` | "oklch(1 0 0)" | config.json | yes |
| `transcript_style.tool_gap` | 8.4 | config.json | yes |
| `transcript_style.tool_chevron` | false | config.json | yes |
| `transcript_style.tool_chevron_size` | 16 | config.json | yes |
| `transcript_style.tool_chevron_gap` | 8 | config.json | yes |
| `transcript_style.tool_chevron_ink` | "#d8d8d8" | config.json | yes |
| `transcript_style.work_lines` | 3 | config.json | yes (1 to 20) |
| `transcript_style.tool_prompts` | {"Bash": "$ ", "Read": ""} | config.json | yes |
| `transcript_style.tool_previews` | {"Read": "Read {filename}", "read_file": "Read {filename}", "Write": "Write {filename}", "write_file": "Write {filename}", "Edit": "Edit {filename}", "MultiEdit": "Edit {filename}", "NotebookEdit": "Edit {filename}", "edit_file": "Edit {filename}", "delete_file": "Delete {filename}", "create_directory": "Create {filename}", "ToolSearch": "Find tool {selection}", "TaskStop": "Stop task", "TaskGet": "Get task", "TaskList": "List tasks", "TaskOutput": "Read task output", "TaskUpdate": "Update task", "TaskCreate": "Create task", "Monitor": "Monitor {tail_file}"} | config.json | yes |
| `transcript_style.tool_inks` | {"Read", "Edit", "MultiEdit", "Write", "NotebookEdit", "Glob", "Grep", "LS", "read_file", "write_file", "edit_file", "apply_patch", "ApplyPatch", "list_directory", "list_files", "search_files", "move_file", "rename_file", "delete_file", "create_directory": each "#86c5ff"} | config.json | yes |
| `transcript_style.goal_outline_width` | 4 | config.json | yes |
| `transcript_style.goal_padding` | 8 | config.json | yes |
| `transcript_style.goal_max_width_fraction` | 0.3333 | config.json | yes |
| `transcript_style.goal_max_height_fraction` | 0.3333 | config.json | yes |
| `transcript_style.goal_ink` | "#ffffff" | config.json | yes |

Keys in `transcript_style` owned by other parts: `pending_outline_width`, `pending_*`, `person_flash_*` (05);
`scanner_*` (06); `modal_outline_width`, `modal_pulse_slowdown` (07); `glyph_*`, `idle_animations`,
`battery_animation_idle_seconds` (08); `highlight_energy`, `highlight_seconds`, `flash_seconds` (03).

### transcript_style keys window.star adds, and keys with only a C++ default

| key | value | source | configurable |
|---|---|---|---|
| `window.star:_transcript_style["reply_measure"]` | 160 | window.star:56 | yes, as `transcript_style.reply_measure` (1 to 400) |
| `transcript_style.reply_width` | 100.0f / 1.5f | src/window_app.h:228 | yes (1 to 100) |
| `transcript_style.markdown` | true | src/window_app.h:263 | yes |
| `transcript_style.conversation_panel` | true | src/window_app.h:264 | yes |
| `transcript_style.link_ink` | unset (then `tab_style.selected_fill`) | src/window_app.h:158 | yes |
| `transcript_style.read_path_ink` | unset (then `link_ink`) | src/window_app.h:158 | yes |
| `transcript_style.code_ink` | unset (then the run's own colour) | src/window_app.h:158 | yes |
| `transcript_style.sent_outline_ink` | 0xffffff | src/window_app.h:185 | yes |
| `transcript_style.goal_fill` | unset (then the panel's fill) | src/window_app.h:179 | yes |

Retired keys the parser accepts and ignores: `goal_label`, `goal_gap`, `goal_max_height_percent`, `goal_min_height`
(window_app.cpp:374-381, 537-539).

### quote_style (config.json)

| key | value | source | configurable |
|---|---|---|---|
| `quote_style.show_marks` | false | config.json | yes |
| `quote_style.outline_width` | 3 | config.json | yes (0 to 12) |

### ui_style keys of the transcript (config.json)

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.bubble_padding_x` | 29.96 | config.json | yes |
| `ui_style.bubble_padding_y` | 21 | config.json | yes |
| `ui_style.bubble_max_percent` | 66.666667 | config.json | yes |
| `ui_style.person_bubble_max_percent` | 50 | config.json | yes |
| `ui_style.entry_gap` | 44.8 | config.json | yes |
| `ui_style.column_inset` | 16.8 | config.json | yes |
| `ui_style.list_column_em` | 0.7 | config.json | yes |
| `ui_style.code_line_height` | 1.3 | config.json | yes |
| `ui_style.quote_line_pitch` | 1.2 | config.json | yes |
| `ui_style.transcript_selection_opacity` | 0.65 | config.json | yes |
| `ui_style.credits_outline_width` | 1 | config.json | yes |
| `ui_style.connecting_text_size` | 56 | config.json | yes |

Other `ui_style`, `ui_colors`, `ui_text`, `tab_style`, `prompt_style` and `ui_flags` keys named above: parts 02, 03, 05, 10.

### C++ constants

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:895:code-hanging-indent-em` | 2 | src/view.cpp:895 | not yet |
| `const:src/reply_images.h:56:images-per-reply` | 8 | src/reply_images.h:56 | not yet |
| `const:src/view.cpp:3022:reply-image-max-height` | 480 * k() | src/view.cpp:3022 | not yet |
| `const:src/view.cpp:1627:image-corner-cap` | std::min(width, height) / 4 | src/view.cpp:1627 | not yet |
| `const:src/view.h:557:sent-pictures-kept` | 32 | src/view.h:557 | not yet |
| `const:src/view.cpp:4669:non-AI-image-text` | alt + " " + "(" + path + ")" | src/view.cpp:4669 | not yet |
| `const:src/reply_orphan.h:118:orphan-max-share` | 0.5f | src/reply_orphan.h:118 | not yet |
| `const:src/reply_orphan.h:122:orphan-spare-px` | 1.f | src/reply_orphan.h:122 | not yet |
| `const:src/view.cpp:5078:tool-line-slack-px` | 2 | src/view.cpp:5078 | not yet |
| `const:src/chat_markdown.cpp:387:growing-link-text-bound` | 200 | src/chat_markdown.cpp:387 | not yet |
| `const:src/chat_selection.cpp:282:link-press-slop` | 3 | src/chat_selection.cpp:282 | not yet |
| `const:src/view.h:242:piece-entry-bytes` | 6 * 1024 | src/view.h:242 | not yet |
| `const:src/view.h:1051:prompt-bytes` | 32 * 1024 | src/view.h:1051 | not yet |
| `const:src/view.cpp:9018:cut-number-group-separator` | ',' | src/view.cpp:9018 | not yet |
| `const:src/transcript_find.h:40:kMaxQueryBytes` | 256 | src/transcript_find.h:40 | not yet |
| `const:src/transcript_find.h:41:kMaxMatches` | 100000 | src/transcript_find.h:41 | not yet |
| `const:src/view.h:287:kFindUnitBytes` | 48 * 1024 | src/view.h:287 | not yet |
| `const:src/view.cpp:5320:find-reveal-fraction` | viewport / 3 | src/view.cpp:5320 | not yet |
| `const:src/tab_order.cpp:645:hide-mode-default` | true | src/tab_order.cpp:645 | not yet |
| `const:src/tab_order.cpp:193:hide-mode-file-header` | "nexus hide mode 1" | src/tab_order.cpp:193 | not yet |
| `const:src/view.cpp:8153:lone-line-second-offset` | view.extent.y / 2 + 1.5f * line | src/view.cpp:8153 | not yet |
| `const:src/view.cpp:8153:lone-line-second-height` | 3 * line | src/view.cpp:8153 | not yet |
| `const:src/view.cpp:6601:goal-ellipsis` | "…" | src/view.cpp:6601 | not yet |
| `const:src/view.cpp:76:usage-cost-heading` | "Session usage" | src/view.cpp:76 | not yet |
| `const:src/view.cpp:85:usage-cost-models` | "Usage by model" | src/view.cpp:85 | not yet |
| `const:src/view.cpp:100:usage-relabel-api` | "API time" | src/view.cpp:100 | not yet |
| `const:src/view.cpp:101:usage-relabel-wall` | "Elapsed time" | src/view.cpp:101 | not yet |
| `const:src/view.cpp:102:usage-relabel-changes` | "Code changes" | src/view.cpp:102 | not yet |
| `const:src/view.cpp:107:usage-price-separator` | "  ·  " | src/view.cpp:107 | not yet |
| `const:src/view.cpp:111:usage-cost-name-gap` | "   " | src/view.cpp:111 | not yet |
| `const:src/view.cpp:4554:usage-grid-title` | "Usage" | src/view.cpp:4554 | not yet |
| `const:src/view.cpp:4534:usage-grid-footer` | "\nUsing API Rate" | src/view.cpp:4534 | not yet |
| `const:src/view.cpp:4535:usage-grid-legacy-footer` | "\nCredits available" | src/view.cpp:4535 | not yet |

Glyphs (bullet, task boxes, thematic break, quote marks) are part 03's (chat_markdown.cpp:45, 77, 95, 98; view.cpp:4696, 4868).

## Disagreements

Square edges (Glenn, 2026-12-05: "No square edges."):
- Conversation panel: when its content overflows, its two upper corners are set to 0 (src/view.cpp:541) and the panel
  meets the divider with a square top.
- Markdown tables: no radius on the table, its cells or the header row's fill; every outer corner and every inner rule
  join is square (src/view.cpp:3751-3765, 3832-3846).

Keyboard first (Glenn, 2026-12-05: "Everything being keyboard navigable FIRST"):
- No key starts a selection in the transcript; `output_selection_keys` bind only once a pointer has made an AI
  selection (window.star:1051-1055, src/view.cpp:7827).
- Quoting a person's message, a notice, a bus message, a work group or one table cell is double-click only
  (src/chat_selection.cpp:260-282, src/view.cpp:3850-3853, 5052-5055); output selection steps AI blocks only
  (src/view.cpp:7835-7837).
- Opening a link in the transcript or a tool line is pointer only (src/chat_selection.cpp:282-288).
- The notice's Details / Hide details button has no binding (src/view.cpp:1999-2006); whether kit focus reaches it is
  Undetermined.

Copies of a value:
- `transcript_style.ink`: "#ffffff" (config.json, shipped) vs 0xf3f3f3 (src/window_app.h:154).
- `transcript_style.person_ink`: "#ffffff" (config.json) vs `ink`, 0xf3f3f3 (src/window_app.h:155).
- `transcript_style.panel_fill`: "#15171b" (config.json) vs unset, falling back to `tab_style.fill` (src/window_app.h:158).
- `transcript_style.command_ink`: "#86c5ff" (config.json) vs unset (src/window_app.h:158).
- `transcript_style.hidden_notice_fragments`: six strings (config.json) vs empty (src/window_app.h:187).
- `transcript_style.tool_inks`, `tool_previews`, `tool_prompts`: maps (config.json) vs empty (src/window_app.h:223-224).
- docs/ui-configuration.md:93 `transcript_style.panel_fill: "#272728"` vs config.json "#15171b".
- docs/ui-configuration.md:100 "File tools use `#aa79dd`" vs config.json `tool_inks` "#86c5ff".
- docs/ui-configuration.md:101-102 work bubbles have a "noninteractive top-left chevron" vs config.json
  `transcript_style.tool_chevron` false.
- The non-AI image text `const:src/view.cpp:4669:non-AI-image-text` repeats `ui_text.image_named`'s format in C++
  instead of reading it (same words today).
- `cutLine` (src/view.cpp:9027) formats `cut_prompt` from the compiled words, not the policy's; unused by the window.

Code vs owner's rule:
- AI replies have no bubble (src/view.cpp:360-366) vs AGENTS.md:250 (undated): "The person’s messages and the AI’s
  replies use dark bubbles." No dated newer ruling found.
- Find counts matches in folded peer talk (`findUnits` -> `hiddenEntry` ignores peer, src/view.cpp:3900-3903) vs
  AGENTS.md:130 "in hide mode it is no transcript item at all" and docs/policy.md:742 "the find bar finds only what shows".
- Find searches a tool line's raw text (src/view.cpp:3913-3916), not its shown label: matches with nothing to light,
  vs docs/policy.md:742.

## Merged, not yet live

Inline at 4.3.2, 4.3.3, 4.3.4, 4.3.5, 4.3.8 and 4.8 (PRs #1005, #998, #944). Touching this part: the transcript's
top/bottom keys move to Command-Option-Up/Down (PR #941, window.star; may be live by client hot reload); Command-L
"Load" is PR #986, in progress (open, unmerged).

## Not yet configurable

Every row marked "not yet" in the C++ constants table of 4.10 (33 items, each with its file:line there), and:

- Upper corners of an overflowing panel squared : src/view.cpp:541
- Table corners and rules square; header fill = `code_fill`, rules = `prompt_style.border` : src/view.cpp:3832-3846
- Code blocks have no fill or box : src/view.cpp:4825-4886
- Tool line cut with no ellipsis : src/view.cpp:5119
- Only http(s) destinations are links : src/chat_markdown.cpp:133
- Find case folding, ASCII only : src/transcript_find.cpp:9
- Peer question test ("?" ending) : src/sync/attention.h:50-52
- Switch bubble words cut at the email : src/model.h:53-58
- Switch and compaction run collapse : src/view.cpp:2533-2545
- Out-of-credits line roles (Strong, Body, Body) : src/view.cpp:5410-5414
- Switch and compaction text role Strong : src/view.cpp:4987, 4992, 5384
- Bus label role Meta : src/view.cpp:4950
- Goal radius = `prompt_style.radius`, goal outline = caret lamp : src/view.cpp:6553, 6538-6552
- /info layout (label to value gap one em) : src/view.cpp:4353-4444
- Usage grid layout (columns, gap) : src/view.cpp:4553-4563
- Heading roles by level (Title for level 1) : src/chat_markdown.cpp:48-49
- Table header role (Strong / MonoStrong) : src/view.cpp:3858-3860
- Mobile tables edge to edge : src/view.cpp:4582-4596
- Details open state not kept across launches : src/view.cpp:1996

## Undetermined

- Whether the server ever stores an empty AI entry (looked: src/view.cpp itemsOf 2439-2560 and message 4447-4600; server
  not traced).
- Whether Prax kit focus traversal (Tab) reaches the Details button (looked: src/view.cpp:1999-2006, kit button call; Prax
  internals not in this repo).
- Corner shape of find-match and selection highlights (PrLayoutHighlight backgrounds; nexus sets no radius,
  src/view.cpp:3996-4001; drawing is Prax's).
- The kit button's own look (radius, fill) for Details: Prax kit theme (part 03 may hold it; not found in nexus code).
- The pixel size of a character for the measure is "about half the body size" (window_app.h:268-272); the true advance
  is the font's.
