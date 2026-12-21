# 4. The transcript column

What stands in an AI tab's output area above the prompt: the AI's replies, the person's sent messages, notices, the
switch, compaction and out-of-credits bubbles, messages between AIs, tool lines, images, the goal, Markdown, the data
cards (`/usage`, `/info`, `/agents`, bare `/name`), hide mode, find matching, and the window's lone centred lines.

Owned elsewhere: the person's message before it is an entry, and balancing (05); the state cursor and bar (06); the
find bar's look and cards (07); motion and scrolling (08); bindings (10); words (02); colours, roles, glyphs (03);
sounds (09); the toolkit (11).

## 4.1 Entries, items and values

The transcript's **entries** each have a **kind**: AI (the AI's text), Person (what the person sent), Notice (a line
from nexus: an answer to a command, a kept refusal, an account switch, a compaction), Bus (a message from another AI)
or Tool (one tool call, "<tool>: <summary>"). The column lays out **items**: one entry, a run of tool entries (a
**work group**), or AI entries joined into one text. A **bubble** is a rounded box around text; a **caption bubble** is
the smaller-padded kind used for notices. **Peer talk** is entries the server marks as part of a turn another AI
started.

`transcript_style` passes through `window.star` (which adds `scanner_curve`, `scanner_motion` and `reply_measure`
when absent); a present key wins, an absent key takes its default, a malformed object is refused whole with a reason,
and `person_ink` absent means `ink`. `quote_style` reaches the drawing through the hooks `app.quote_width` and
`app.quote_marks`; a width outside 0 to 12 points is ignored.

The server writes nothing of its own into a conversation; its events and confirmations go to its log (S9, R095). The
only server lines a person sees are the kept ones: what the person sent that was not sent, a switch the person asked
for that did not happen, a login that will end, the answers to the person's own commands (R111), and the
account-switch, compaction and out-of-credits bubbles. A line never says only that something was a command or was not
sent (R096). A broken session is a red cursor (R033).

## 4.2 The column

Everything in the column belongs to the session it shows: scroll position, selection, find, folds and the bar are that
session's own, restored exactly when the person switches back (R216, R224; 0.2.17). One scrolling column of items,
newest at the bottom, the prompt under it, inside a dark rounded panel the prompt's width. The AI's text starts on the panel's left edge (shared with the bar's first lamp and the prompt's text); the
person's messages end on its right edge. Every size in points is multiplied by k.

```
  .- panel: prompt_style.width %, panel_fill, radius ---.
  | AI reply text, no box, up to reply_width % ...      |
  |                       .- person bubble --------.    |
  |                       '------------------------'    |
  | .- notice caption -.                                |
  | ### knight rider bar (part 06)                      |
  '-----------------------------------------------------'
  .- prompt (part 05) ----------------------------------.
```

**Panel** (`transcript_style.conversation_panel` on): `prompt_style.width` percent of the window (on a tablet the
window less `ui_style.tablet_edge` each side), centred, `ui_style.footer_padding` below the tab strip; fill
`transcript_style.panel_fill` (else `tab_style.fill`); outline `ui_style.output_border_width` in
`ui_colors.output_border`, inside the edge; corners `transcript_style.radius`. Padding inside: top
`ui_style.bubble_padding_y`, right `ui_style.bubble_padding_x`, bottom the caret's room below (part 05), left the
prompt's left text inset (border plus `prompt_style.padding_x`). When the content is taller than the area, the panel's
top meets the tab strip's divider (its top margin becomes minus the border width). Build this: the panel keeps all four
corners rounded at `transcript_style.radius` when it meets the divider, its content clipped to them (R020).

Panel off: the column is `prompt_style.width` percent wide, centred, `ui_style.column_inset` of padding at the top, no
fill, no outline.

Items stand `ui_style.entry_gap` apart, packed to the bottom. AI-side items align left, person entries right; in the
panel a person entry's right margin is the caret's room below less `ui_style.bubble_padding_x`, so its right edge lines
up with the prompt's caret.

**Order, top to bottom:** the transcript's items; the AI's reply still arriving (when it does not join the last item);
"Compacting…"; the problem line; the sign-in caption; the cut line; the out-of-credits bubble; the state cursor or bar
(part 06); the person's sent-and-unread prompts, then those sending, then the held bubble (part 05). When any of the
last group shows, or the last entry is the person's, the bar is taken out of the flow and drawn beside those person
bubbles **only** when nothing stands after the transcript's entries (`!afterTranscript`); whenever a growing AI reply,
"Compacting…", the problem line, the sign-in caption, the cut line, or the out-of-credits bubble was drawn after the
transcript, the bar stays in its own flow row below them so nothing draws over or under it (part 06).

**Following.** The view follows the newest item while at the end and holds still when scrolled up; each tab keeps its
own place. Only items in sight plus a screen either side are laid out; measured spacers stand for the rest (Build
this: live style or hide-mode edits also invalidate `view.hiddenItems`, which v1.0.35 leaves stale until transcript
generation changes). An AI entry over 6 KiB (fixed) is cut into pieces when it comes into sight, invisibly.

**Tones.** chat (`transcript_style.ink`): AI text, table cells, and the switch, compaction and credits lines (each
re-inked); person (`person_ink`): the person's bubbles; notice (`notice_ink`): notices, the problem line, sign-in
caption, cut line, lone lines; status (`status_ink`): tool lines, image waiting lines, the dashboard status line.
Selected transcript text is backed by `prompt_style.selection` at `ui_style.transcript_selection_opacity`; highlights
are square per line piece (11.9).

## 4.3 Bubble kinds

Two geometries: **Bubble**, padding `ui_style.bubble_padding_y` top and bottom and `bubble_padding_x` at the sides;
**Caption**, padding `transcript_style.caption_padding_y` / `caption_padding_x`, at most
`transcript_style.reply_width` percent of the column. Every bubble's corners are `transcript_style.radius` × k;
outlines are drawn inside the rounded edge.

### 4.3.1 The AI's reply

Plain text on the panel, no box, from the left edge. Build this: the AI's reply has no bubble, as live; the dated
rulings on its width and edge (R073) treat it as unboxed text, and R040's dark reply bubble is not built.

```
  ## Heading                                 <- no fill, no padding
  A paragraph wraps at the measure: the smaller of
  reply_measure characters and reply_width % of the column.
   • list item
  ▏quoted text (muted)
  code block lines keep the full reply width ..............
```

- Width `reply_width` percent of the column (two thirds, R073). Prose measure: the smaller of `reply_measure` × 0.5 ×
  body size (half the body size estimates a character; the true advance is the font's) and (column − panel padding) ×
  `reply_width` / 100 − indent (a list gutter or quote bar). Code, tables and images keep the full reply width.
- The first line is seated on the reply's top edge via a metric-snapped negative top margin (`firstLineClearance`:
  font ascent/descent half-leading snapped to the target pixel ratio, using `quote_line_pitch` when a quote opens the
  reply), so the gap above reads as one entry gap.
- **Orphans.** A paragraph whose last line would be one short word (at most half the line, fixed), after a line of two
  words or more, breaks one word earlier when the pair fits with 1 px to spare (fixed). Not applied to code, to the
  last paragraph of a reply still arriving, or to a paragraph cut between pieces.
- **Arriving.** One label per paragraph, so only the last is set again as words arrive. A trailing `[` that may start
  a link is held back until it closes, its text passes 200 bytes (fixed) or a blank line follows. When a slash command
  (`/model`, `/usage`, `/info`, `/agents`, etc.) executes while streaming `growing` text is already visible on screen,
  that visible `growing` text MUST be sealed/committed into the transcript first so the command's notice/output always
  renders **below** text already shown (R243). Glyph birth: 08.
- **Joined.** An AI entry marked `continues`, after an AI item with nothing shown between, draws in that item as one
  text; arriving text joins the same way. Standalone, non-continued AI reply blocks whose gathered bytes are solely
  ASCII whitespace (`' '`, `'\t'`, `'\n'`, `'\r'`) are dropped without emitting an empty transcript bubble, whereas
  cut or continuing streaming chunks keep their whitespace verbatim so split replies never lose spaces; on Antigravity,
  an ACP empty-model-step refusal on a wake, peer, or post-tool turn completes cleanly with `"ok"` and zero error notice
  (R249). On Grok and Antigravity ACP turns, step boundaries (`response_completed`, `turn_completed`,
  `tool_call_delta_chunk` on Grok; parent `tool_call`, `tool_call_update`, `agent_thought_chunk`, `plan`,
  `user_message_chunk`, and `steered_end` on Antigravity) close open assistant text blocks via `text-end` so consecutive
  model steps never concatenate across a period without whitespace, while Antigravity sub-agent `<subagentId>:<callId>`
  tool calls never split mid-sentence parent streaming and each new Antigravity step re-arms quota prefix buffering
  (R255). In **both** modes (hide mode on and off), AI text after AI text with nothing shown between (directly adjacent, separated only by tools hidden in both modes by `hidden_tool_prefixes` or `!show_tools`, or separated by entries hide mode omits) — as well as live growing AI text immediately after a visible AI item — stands
  as a continuation (`Part::ContinuedReply`, `kItemContinuesReply`): top margin −(`entry_gap` − `line_pitch`), reading as one reply with a paragraph's gap (`ui_style.line_pitch`) so toggling Command-H never shuffles adjacent AI blocks when nothing visible changes (R258).
- **Edges.** An empty reply is an empty block with the entry gap around it (Not determined: whether the server ever
  stores one). A word longer than a line breaks inside itself. Nothing scrolls sideways; there is no minimum width.

### 4.3.2 The person's message

```
                     .------------------------------.
                     | text in person_ink, lines    |
                     | balanced, at most 50 %       |
                     '------------------------------'  <- right edge = caret inset
```

Bubble geometry, at most `ui_style.person_bubble_max_percent` of the column, then narrowed by part 05's balancing;
fill `transcript_style.fill`; text Body (Strong with `person_bold`) in `person_ink`. A message whose whole text is a key
of `transcript_style.message_inks` takes that colour (shipped: none). With `sent_outline_width` above 0 an outline in
`sent_outline_ink` is drawn inside the edge (shipped: none). Markdown keeps the person's line feeds. What the person
typed is what the bubble shows (R226): with `transcript_style.person_headings` `"as_prompt"` (shipped), a heading in
the message (a `#` line, or a line over a line of `=` or `-`) draws at the body's size and in the person's weight, as
the prompt drew it (05), its markers hidden as before; bold inside it draws plain and code stays code. So a stray `=`
typed under a line never makes the message a title. `"headings"` draws a person's headings as an AI's reply does
(4.4.1); any other value is refused. AI replies, notices and bus messages are not affected. Pictures sent with it stand
above the text bubble (4.4.9); a message of images alone has no text bubble.

### 4.3.3 Notice

```
  .- caption bubble ------------------------------.
  | Answer text, Markdown, line feeds kept         |
  | [Details]          <- only with technical detail
  '------------------------------------------------'
```

A Notice entry that is not a switch or a compaction: an answer to the person's command, or a kept line (4.1). Caption
geometry, fill `transcript_style.fill`, left edge, notice tone in `notice_ink`. With technical detail the plain sentence
shows, then a toolkit button (Default medium, 11.4) reading `ui_text.show_details`; pressed, the whole text and
`ui_text.hide_details`. The open state is per session and entry (R216) and not kept across launches. It has no key (R210, R211;
10.10). A notice carrying an account email that is not a switch
line checks valid UTF-8 boundaries at `accountEmailEnd` and draws as one Body label in the status tone;
`switch_email_ink` is read only by a branch no entry reaches.

### 4.3.4 Problem line

The window's own one-line answer under the transcript: why a prompt was not sent, a command's local answer, a link or
upload failure, "This tab shows no session that can be archived." A refused live settings edit is never one: it draws
nothing in the window (R220; 2.7). It is not a transcript entry. Notice look; several from one press join with line feeds. It ends on the
person's next key down in an AI tab that is not a modifier alone, before the key is handled, so a line that key writes
still shows.

### 4.3.5 Sign-in caption

While no sign-in card shows, the selected session's sign-in failure, if any, is one more notice-look caption saying
why. The window draws no sign-in progress caption. It ends on the person's next key in the tab.

### 4.3.6 Cut line

When pasted or quoted text was cut to fit 32 KiB (fixed; when: part 05), one caption on that tab, Body, notice tone,
`ui_text.cut_prompt` with `{omitted}` and `{given}` in bytes, digits grouped in threes with "," (fixed), read from the
policy's words. The transcript scrolls to its end to show it.

### 4.3.7 Account-switch bubble

```
  .-----------------------------------.  fill ui_colors.switch_fill
  | Switched to someone@example.com   |  Strong, ui_colors.switch_ink
  '-----------------------------------'  outline ui_colors.switch_outline
```

The session's account changed, automatically or by the person (R038). Caption geometry, outline
`ui_style.credits_outline_width`. The words end at the email (fixed; a label in parentheses after it is not drawn), or
name the account when it has no email. Shown always, hide mode and notice filters included. A run of switches is one
bubble, the latest (R106); a switch the person then works after stays.

### 4.3.8 Compaction bubble

The harness compacting the AI's context (R107). While it runs, one bubble at the foot reads
`transcript_style.compaction.running`; when it ends, an entry marked `compaction` stays, reading `.done`. The switch
bubble's shape and light blue with white text (R036): fill `compaction.fill`, outline `credits_outline_width` in
`compaction.outline`, one Strong line in `compaction.ink`. Colours accept "oklch(L C H)" or "#rrggbb"; words are 1 to 64
bytes, one line. A run of compactions is one bubble; when a compaction entry is last and the harness compacts again,
its words become `running`. Shown in hide mode. nexus's own `/compact` writes nothing into the conversation.

Two persistent markers share this bubble. The merged session reads `compaction.merging` after `/merge` and the
fresh session reads `compaction.closed_all` after `/close all`. Both keep their own wording during later compaction.

### 4.3.9 Out-of-credits bubble

```
  .-----------------------------------------.  fill ui_colors.credits_fill
  | Out of credits                          |  Strong (ui_text.credits_out)
  | someone@example.com                     |  Body, when the server named it
  | Resets at Mon 1 Dec, 4:00 AM            |  Body, when the harness gave a time
  '-----------------------------------------'  outline ui_colors.credits_outline
```

The session's state while its account is out of credits, never an entry (R102, R103, R105): drawn at the foot in both
modes, never stacked, gone when credits return or the account changes, surviving `/clear`. Credits return — clearing the
out-of-credits bubble and restoring the pulsing blue Knight Rider bar — immediately on live non-errored turn progress
(`Text`, `Tool`, or `ChildAgents`), as well as on `Done(Ok)`, so long turns held open by background subagents never
leave a stale "Out of credits" card on screen while the AI works (R247, refining R102, R103, R156). Caption geometry, left
edge, outline `credits_outline_width`; lines in `ui_colors.credits_ink`: `ui_text.credits_out` (Strong), the account's
email else its name (Body), `ui_text.credits_resets_at` in local time with the `clock` names (Body). At rest while out (`Idle`), no state cursor
draws (`None`); as soon as the person sends a prompt (`view->outgoing` Frame 1 `Busy`) or a turn tries to run (`Busy`/`Working`), `sync::showsOutOfCredits` and `Hub::refresh` suppress the bubble (`view.credits.out == false`) while the blue working strip pulses (keeping `Hub::rawCredits` friend presence and ethical `Supervisor::creditsHeld` / `waitUntil_` holds intact), returning the bubble immediately if the turn hits the usage limit again. Whenever any session on the account answers without error (`out.answeredOn`) or a usage lookup reports `CreditVerdict::Available`, `Credits::available`, `Supervisor::creditsAvailable`, `Drivers::accountCreditsAvailable`, and `Hub::clearAccountCredits` clear the bubble, `creditsHold_`, and `<dir>/credits` (`CreditsBook`) across every sibling session using that account (R257; part 06). Passive session waits (`Hub::setWaiting` for one-shot self-wakes, unreleased `nexus_own` ownership, and file/`nexus_ssh` jobs, plus `Supervisor::activity` held wakes `heldWake_`/`limitWake_`) are tracked separately from active supervisor/child work so passive waits show blue `Working` while credits remain, yield immediately to `Idle` (`CursorState::None`) + the `"Out of credits"` bubble when out without blocking `/account` switch credit lookups or marking peers working, normalize `Idle` agent counts to `0`, and carry `CreditsBook` across hot-swap `Drivers::adopt` and `/clear` cold restarts (R261, R263). On Antigravity ACP (`agy acp`), launching
with `userSettings.useAiCredits = true` seeded in `<home>/.gemini/config/config.json` enables Google One AI overage
credits (`beyond = true` only when spendable credit balance meets `minimumCreditAmountForUsage` / `minimumUsableCreditAmount`,
filtering dust balances), and `Hub::usageLooked` returns `CreditVerdict::Available` for `antigravity` alongside `codex`
whenever `beyond` holds even if all 5-hour quota buckets read 100%, clearing stale `"Out of credits"` bubbles (R253).

Every harness shows this same bubble (R225). Grok is the case that needs reading: when Grok refuses a prompt with a
generic error, its driver logs the error's code and data (emails and token-like runs redacted) and reads Grok's own
billing (the read the turn's start made, else one query, at most once until a turn succeeds). Included credits used up
(100% or more) with on-demand billing off is out of credits, resetting at the billing period's end, so the bubble shows
the account's email and that reset time. On-demand billing on, credits left, or a billing read that tells nothing
leaves the refusal as it was (the session is Down); no cause is made up.

### 4.3.10 Message from another AI

```
  .------------------------------------------.
  | message from rowan          (Meta)       |  all in transcript_style.bus_ink
  | Body text, Markdown, line feeds kept.    |
  '------------------------------------------'  at most bubble_max_percent %
```

A Bus entry: the sender, a line feed, the body, shown whole, never folded (R039). Bubble geometry, at most
`ui_style.bubble_max_percent` wide, fill `transcript_style.fill`, left edge. First line `ui_text.bus_label` with
`{sender}`, Meta role; every run, links included, in `bus_ink`. Hidden in hide mode by the shipped `kinds` (4.6).

### 4.3.11 Tool lines and the work group

```
  .- caption padding, at most reply_width % ---------.
  | $ git status                                     |  Mono, command_ink
  | Read view.cpp                                    |  tool_gap apart
  | Edit window_app.h  (a long line is cut at the ed |  no wrap, no mark
  '--------------------------------------------------'
```

Consecutive tool entries are one work group: fill `transcript_style.fill`, radius, caption padding, at most
`reply_width`, aligned start; lines `tool_gap` apart; Mono role (`ui_style.tool_size`, `tool_pitch`).

- Lines shown: the latest `work_lines` (1 to 20). Each is one line, cut at the last whole character that fits (the
  reply share less padding, the chevron and 2 px, fixed), with no ellipsis (fixed).
- Label: a `tool_previews` entry gives a fixed label in which `{filename}` is the path's last part, `{tail_file}` the
  file a `tail` command reads, `{selection}` the text after "select:"; else a `tool_prompts` entry replaces
  "<tool>: " with its prefix; else the raw text.
- Colour: `tool_inks[tool]`; else for Read `read_path_ink`, then `link_ink`, then `tab_style.selected_fill`; else
  `command_ink`; with no command ink, `ink` for a tool with a prompt and `status_ink` otherwise. Shipped: every line
  light blue.
- http(s) links in a line take the link colour and open on a press (keys: 4.10).
- Chevron: with `tool_chevron` on, an icon `tool_chevron_size` wide in `tool_chevron_ink` at the top left, the text
  inset by size plus `tool_chevron_gap`. Shipped off.
- A click opens nothing (R108); a double-click on any line quotes every line of the group.
- Always hidden: lines starting with a `hidden_tool_prefixes` entry. Hidden in hide mode (4.6).

### 4.3.12 Goal overlay

```
  .=== goal_outline_width, caret lamp + glow ===.
  |  Finish the release notes and ship v1.0.20  |  bold, goal_ink, centred
  '============================================='  radius prompt_style.radius
```

The active goal of the shown AI tab's session, on AI tabs only, in both modes (R110): a box fixed at top centre of the
output area, `ui_style.footer_padding` below the panel's resting top (the same place when the panel is flush); the
transcript scrolls under it; it takes no pointer input. Padding `goal_padding`; outline `goal_outline_width` in the
caret's lamp colour with its glow; corners `prompt_style.radius`; fill `goal_fill`, else the panel's fill, else
`ui_colors.background` with the panel off; text Body size and line height at `ui_style.bold_weight` in `goal_ink`. At
most `goal_max_width_fraction` of the area wide and `goal_max_height_fraction` tall; a longer goal is cut to the longest
start that fits and ended with "…" (fixed). Over the bubbles, under popups and cards. `/goal` answers the whole text.

## 4.4 Markdown

With `transcript_style.markdown` on, text is parsed with task lists, tables and autolinks; raw HTML is escaped; link
destinations are the parser's safe set; off, each message is one plain label, as is one that parses to one plain
paragraph. The person's text, notices and bus messages keep their line feeds; the AI's soft breaks become spaces.

Blocks stand one `ui_style.line_pitch` apart, except after a heading or an all-bold paragraph (`heading_gap_lines`
line pitches) and a plain paragraph leading into a list (`lead_gap_lines`) (R109).

**4.4.1 Headings, emphasis and thematic breaks.** Level 1 is the Title role, 2 to 6 Heading (fixed). Emphasis is
italic at the surrounding weight; strong is Strong; both is bold italic.

In v1.0.35 (`src/chat_markdown.cpp:75-78`), a thematic break (`---`, `***`, `___`) emits literal box-drawing text
(`"────"`, ~232 px wide) as a text paragraph rather than a divider rule. **Build this:** render `ThematicBreak` as a
full-measure horizontal divider rule spanning the block's available width (the reply measure in an AI reply, or the
bubble's inner width in a bubble or notice): a 1-point (`ui_style.output_border_width × k`) hairline with rounded
ends in `prompt_style.border` (else `ui_colors.control_divider`), vertically centred in a `line_pitch`-tall block row.
The rule takes no text selection highlight, emits no plain-text characters, and copies as `---` in Markdown copy.

**4.4.2 Inline code.** The monospace face at the Mono size plus `code_size_offset`, line height
`ui_style.code_line_height` × its size, padded `code_padding` left and right; with `code_background` on, a chip filled
`code_fill` with corners `code_radius`. Colour `code_ink` where set, else the text's own.

**4.4.3 Code blocks.** Mono, no fill, no box (fixed). Each line's leading whitespace is one span that does not wrap; a
long line wraps inside under a hanging indent of 2 body em (fixed). Full reply width; no sideways scrolling.

**4.4.4 Quotes.** A row: a thin bar, then the quoted paragraphs; no box; the prompt draws them the same (R067, R068).

```
  ▏quoted text in the prompt's ink, muted,
  ▏lines a little closer than body lines
```

Bar `quote_style.outline_width` × k (at least 1 px), round ends, in `link_ink` else `tab_style.selected_fill`; gap to
text the larger of the bar width and half of (`prompt_style.padding_x` − bar width). Text Body regular, `prompt_style.ink`
at `ui_style.prompt_markup_opacity`, lines `quote_line_pitch` × font size apart, paragraphs `list_item_gap_lines` apart.
One `bubble_padding_y` from what is above and below; at a person bubble's edge, as far from it as a body line.
`quote_style.show_marks` adds opening and closing marks in Heading and the link colour (shipped off).

**4.4.5 Lists.** An item is a row: its marker in a fixed gutter, then its text. Markers: "N." for ordered items, the
bullet glyph otherwise, plus a task box glyph for task items (part 03). Indent: body em × (`ui_style.list_column_em` ×
the ancestors' marker columns + (depth − 1) × `list_gap_em`); gutter: body em × (`list_column_em` × the marker's
columns + `list_gap_em`). Items stand `list_item_gap_lines` apart. The marker is outside the selection.

**4.4.6 Tables.**

```
  .-----------+----------.   header row: fill code_fill
  | Name      |    Value |   rules: ui_style.output_border_width in prompt_style.border
  +-----------+----------+   cell padding: caption_padding_y / _x
  | alpha     |       12 |   outer corners rounded
  '-----------+----------'
```

Automatic layout, at most the reply's width, on the start edge; cells in the chat tone, aligned as the Markdown says
(`:---:` centre, `---:` end); header text Strong (code MonoStrong, fixed). Every Markdown table in the transcript (an
AI's reply, a notice, a server answer) has its four outer corners rounded at `ui_style.table_corner_radius` × k, each
corner cell rounding its rules and its fill with it, so the header fill is clipped to them (R020, R223).

**Highlighted cell.** A cell written whole between `==` (`==**7**==`) is highlighted: its markers are gone and its
words stand on a rounded chip filled with the working blue (the busy cursor's bright end, `ui_style.cursor_busy_bright_*`,
06), corners `ui_style.table_highlight_radius` × k, padded `table_highlight_padding` × k at its two ends, its ink
`ui_colors.table_highlight_ink`. Only a whole cell: `==` inside a cell's words is text (`a == b`). /agents' total uses
it (4.5.4).

Too wide: words break only in the columns that must, the
column with the longest word first; the table never passes the reply's edge or scrolls. A table cut between pieces
keeps its column widths through two unseen sizing rows. On iOS and Android a reply holding a table stretches to the
column's full width and its tables stand outside the prose measure (fixed). A double-click in a cell quotes that cell
alone (R065).

**4.4.7 Links.** Only `http://` and `https://` destinations become links (fixed), written out, autolinked (`www.`
too) or through an entity; any other scheme is its text. Drawn in `link_ink`, else `tab_style.selected_fill`; in a bus
message in `bus_ink`. A press and release on the same link, moving at most 3 px (fixed) with nothing selected, opens it
in the browser (keys: 4.10).

**4.4.8 Images in an AI reply.** In v1, outside a table, `![alt](/absolute/path)` becomes its own paragraph.
Only an AI reply with a session requests the file from the server. Table cells, relative paths and remote URLs
show the alt text and parenthesised destination. The server checks the resolved path and opened file against
the session's permitted roots and exclusions. It requires a regular file with one hard link. The server and
window check the bytes for PNG, JPEG, GIF or WebP, with limits of 10 MiB, 8,192 pixels per side and
33,554,432 pixels total (`src/server/reply_image.cpp`, `src/image_check.h`).

**Additional v2 requirement (#2077).** Resolve a workspace-relative reference such as `![Plot](./work/plot.png)`
in the sending AI's workspace on the server, both live and after reopen. Apply the same file and image limits.
Keep a readable fallback for missing or refused files, including traversal and symlinks escaping the workspace.

At most 8 per
reply (fixed), counted across pieces. As wide as the reply's share up to its own pixels at the display's ratio (R071),
ratio kept, at most 480 × k tall (fixed), left aligned, nothing behind it, corners `radius` capped at a quarter of its
shorter side (fixed) (R021). While asking the server (`Wanted` or `Fetching`), it shows `ui_text.image_waiting` (`status` tone); only once the
bytes have arrived and the image is decoding (`PictureState::Loading`) does an empty rounded box of its final size
hold the space. Otherwise one BodySmall stand-in line,
wrapping, selectable:

| State | Words | Tone |
|---|---|---|
| reply already showed the most | `ui_text.image_more` (once, `{count}`) | notice |
| tab has no session | `ui_text.image_no_session` | notice |
| asking the server | `ui_text.image_waiting` | status |
| server refused | `ui_text.image_not_shown` with the reason | notice |
| did not decode | `ui_text.image_not_shown` with `ui_text.image_undecodable` | notice |

`{image}` is the path, or `ui_text.image_named` with alt text. In anything but an AI reply an image is the words
`ui_text.image_named` formats (alt, then the path in parentheses), Body. A non-path destination is the alt text then
" (url)".

**Build this (R237, #1098; settled by v1 PR #1298 `89992205`; related: #1075, #1076):**
- **Quote (double-click / double tap).** Double-clicking a displayed reply image (or double-tapping it on touch) **attaches** the image's original bytes to the current prompt draft the same way a paste does (not a `> ` text line; 05). Existing draft text and the system clipboard are untouched, the prompt takes focus, and the transcript does not move; on send, the recipient receives the image itself.
- **Copy Image (right-press menu).** Right-pressing a displayed reply image (or sent picture in 4.4.9) opens a one-row right-press menu at the pointer, styled like the session menu, labelled `ui_text.image_copy`. A click, a press slid onto it, or `Enter` copies; `Escape`, a press elsewhere, or a scroll closes it. While open, the menu takes keys on press only. Port v1's `models/ImageMenu.tla` for the v2 menu state model.
- **Touch long-press.** On touch platforms, a `1000 ms` long press (`ui_style.image_long_press_ms`) copies the image directly at original resolution. Moving past the slop or lifting early does nothing new.
- **Feedback.** Copying an image (right-press `Copy Image` or touch long-press) plays the tab bloop (`sounds.select`) **exactly once per image copy**, never `sounds.copy`. `Command-C` / `Control-C` of a mixed selection keeps `sounds.copy`. A white flash (`ui_colors.image_copy_flash`) plays inside the image frame only, peak opacity `0.25` (`ui_style.image_copy_flash_opacity`), `150 ms` (`ui_style.image_copy_flash_ms`), in one smooth envelope.
- **Original bytes & background decode.** Copied and quoted bytes are always the original file as the server read it, never the display copy, including across machines (`A10` `sync.blob`). Full-size pixels are added from a background thread.
- **Mixed text + image selection.** In a mixed selection, each image is taken whole and tinted. Copying once (`Command-C` / `Control-C`) writes HTML in reading order plus plain text with `[Image: alt (path)]` (`ui_text.image_clip_text`).
- **Config keys.** `ui_flags` (`image_quote`, `image_copy`, `image_copy_rich`); `ui_style` (`image_long_press_ms`, `image_copy_flash_ms`, `image_copy_flash_opacity`); `ui_colors.image_copy_flash`; `ui_text` (`image_copy`, `image_clip_text`, `image_copy_failed`).
- **Fixture & verification.** One `paragraph, image, paragraph` unit fixture covers all interactions, plus a real paste round-trip on macOS in the nightly.
- **Known platform gaps.** Linux has no image clipboard flavour (HTML and text only); Android has no clipboard; iOS cannot attach files yet.

**4.4.9 Pictures the person sent.** In the message's entry above its text bubble, right aligned, each its own
picture, `ui_style.footer_padding` apart and above the text; as wide as a person bubble at its widest where the pixels
allow; height cap and corners as 4.4.8. The window keeps the last 32 (fixed); an older message shows its marker text.

**4.4.10 Math.** In v1.0.35 (`src/chat_markdown.cpp:175-188`), `parseChatMarkdown` configures `prMarkdown` with task
lists, tables and autolinks only and no math extension, leaving raw `$...$` and `$$...$$` LaTeX delimiters and
commands visible in chat bubbles (e.g., `$\\le 12\\text{k}$` rendered as `$\\le 12\\textk$` after backslash/brace
handling, and `$\\to$` left raw). **Build this:** parse inline `$...$` and display `$$...$$` math spans (outside
code spans and fenced code blocks, and without matching ordinary currency amounts such as `$5` or `$10 and $20`
following standard opening/closing boundary rules), strip the `$` / `$$` delimiters, and render math cleanly using
typographic Unicode symbols and upright/italic formatting:

- Common operators, relations, arrows, Greek letters and symbols (`\\le` -> `≤`, `\\ge` -> `≥`, `\\ne` -> `≠`,
  `\\approx` -> `≈`, `\\equiv` -> `≡`, `\\to` / `\\rightarrow` -> `→`, `\\leftarrow` -> `←`, `\\leftrightarrow` -> `↔`,
  `\\Rightarrow` -> `⇒`, `\\times` -> `×`, `\\cdot` -> `·`, `\\pm` -> `±`, `\\div` -> `÷`, `\\infty` -> `∞`,
  `\\alpha`..`\\omega`, `\\Delta`..`\\Omega`, `\\sum`, `\\prod`, `\\int`) render as their Unicode glyphs, and
  `\\text{...}` / `\\mathrm{...}` unwrap cleanly as upright Body text without losing braces or leaving raw backslashes.
- Simple superscripts (`^{...}` / `^x`), subscripts (`_{...}` / `_x`) and fractions (`\\frac{a}{b}`) render cleanly
  (Unicode superscripts/subscripts or positioned smaller runs, and clean `a/b` or stacked layout) without raw TeX
  syntax leaking; display `$$...$$` sits in its own centred or indented block at the reply measure with `line_pitch`
  spacing above and below.
- Markdown copy keeps the original `$...$` / `$$...$$` source; plain-text copy and Find match the rendered text.

## 4.5 Data cards

Answers recognised by their text draw as cards: left aligned, kept in hide mode, in the usage box (bubble padding,
Bubble fill and corners; an AI reply that is one gains a box), blocks `bubble_padding_y` apart. Fixed words: 4.11.

**4.5.1 Legacy cost report.** Retain this renderer for older transcripts. Current `/usage` follows 4.5.2.
Recognise AI or notice text starting with “Total cost:” and containing “Total duration (API):”, or an AI reply
directly after the person's `/usage` (skip intervening tool lines). Draw “Session usage” as a Heading. Each
“name: value” line forms a block with the name in Strong, a three-space gap and the value in Body. Relabel the
names “API time”, “Elapsed time” and “Code changes”. After “Usage by model:” draw “Usage by model” in Strong,
then a block per model with the name in Strong, its price after `  ·  `, a line feed and the rest in BodySmall.
“Prompt cache” lines follow the same layout.

**4.5.2 /usage percentages.** The usage card lock in `AGENTS.md` supersedes R244. The server sends a
notice with the marker `**Usage**` and a line feed. The window hides that marker. It draws only the rows below
in Body, names start-aligned and balances end-aligned, two columns `caption_padding_x` apart.

- Claude shows `Weekly x% used` and a row such as `Fable y% used` for each reported model, in name order.
  Without a known weekly percentage the card stays silent.
- Every other harness shows `Usage x% used`. Use the highest known active percentage across its windows.
- For each figure take the maximum active reported percentage for that row, truncated to an integer and capped
  at 100. Omit unknown figures. When none qualify, show no bubble. Lookup failures belong in the server log.
  Omit retry text, context, tokens, cost and API-rate lines.

For older transcripts, `% left` and ` unavailable` rows keep the Strong title “Usage”. Preserve the old “Using API
Rate” footer, also shown for “Credits available” when a row has “0% left”. A notice starting
`**Subscription usage**` gets the usage box and draws as Markdown.

**4.5.3 /info card.** Trigger: a notice starting "**Session info**" that parses as sections ("**Title**" opens one;
"- **Label:** value" is a labelled row; any other line or "- value" an unlabelled row; the first section is "Session
info" with a row); else plain Markdown. Each title Strong in `notice_ink`; sections one `line_pitch` apart; rows start
`heading_gap_lines` under the title. A labelled section is a borderless two-column table: labels Body in `notice_ink`
at `prompt_markup_opacity`, values one body em to their right (fixed), rows `list_item_gap_lines` apart. A section of
values alone is one column. Values are inline Markdown: code in the monospace face with no chip, links in the link
colour. As wide as its content.

**4.5.4 /agents answer.** `/agents` is answered by the server in every state (working, idle, out of credits, signed
out), never handed to the AI, and changes nothing (R093, R223). Its answer is one notice bubble (4.3.3) holding one
Markdown table (4.4.6) and nothing else: no heading line. The count is the knight rider bar's (06), the AI's own turn
among them.

Every child agent counts under its real model and effort on every harness (R260, v1.0.44, PR #1126): Antigravity
children by `invoke_subagent`'s `Model` and `TypeName` (`browser` is `flash`, any other type inherits the session's),
confirmed from the child's own transcript once it names a model; Muse children by the item's `modelId` and
`reasoningEffort`, else by role (`general-purpose` and `spark` are `muse-spark-1.3` at `medium`, `wonder` is
`muse-wonder-1.0` at `medium`), else the session's. A child keeps its model and effort across `send_message`,
`manage_subagents` and later turns of a parked host. A session whose model or effort reads `default`, `selected` or a
family prefix is shown by its effective model and effort. Up to 1024 children are named one by one; past that the
count stays true and no child becomes a parent row. Check v2 against `app/drivers/adapters.cpp`
(`park_antigravity_turn`, Muse role defaults), `app/sync/session_cursor.h` (`kMaxChildLabels = 1024`, true
`child_count`), `app/window/transcript.h`, `scripts/views/ui_dsl.star`.

```
  .-------------------------------------------.
  | Model      | Agents | low | medium | high |   header row: code_fill, Strong
  |------------+--------+-----+--------+------|
  | Opus 5.5   |   6    |     |   3    |  3   |   most agents first,
  | Sonnet 5.5 |   1    |  1  |        |      |   then by name
  | **Total**  | (7)    |  1  |   3    |  3   |   bold; (7) on the light-blue chip
  '-------------------------------------------'   outer corners rounded
```

- **Rows.** One per model, by its short name: a Claude model id becomes its family and version (`claude-opus-5-5` is
  "Opus 5.5"; a date part and a `[1m]` suffix are left out); other harnesses' names stand as given. Most agents
  first; ties by name, so the order never changes between two asks. A child whose model is not known is counted on a
  row named `—`.
- **Columns.** "Model" (start-aligned), "Agents" (centred), then one column per effort level some agent runs at, in
  the order none, minimal, low, medium, high, xhigh, max (any other level after them, by name), each centred, a zero
  left blank. A child with a known model but no reported effort counts at that model's default effort. When no
  agent's effort is known there are no effort columns; when some are known and some not, a `—` column comes last.
- **Total.** The last row: "Total" in bold, the grand total in bold on the highlighted chip (`==**7**==`, 4.4.6),
  then each effort column's total in bold, blank for zero.
- **None at work.** The answer is the one line "No agents at work".

The AI's own turn counts at the session's effective model and effort (when `session.info.model` or `effort` is unset, `"default"`, `"selected"`, or an alphabetic family prefix such as `"gemini"`, `Hub::applyMessage` resolves it against `aiInfo` and the catalog's `order` and `default_efforts`; R262). Up to `kMaxChildLabels = 1024` child `(label, model, effort)` entries cross `child-agents` while `Hub::setChildren` tracks true `childCounts_[id]` so child counts above `1024` render overflow children on `—` instead of turning them into parent rows (R262). What each harness reports of a child agent (nothing is looked up over the network; it shows as `—` or falls back as above):

| harness | count | model | effort |
|---|---|---|---|
| Claude | yes | yes (the Agent call's, then the child's own messages') | no |
| Codex | yes | yes | yes |
| Grok | yes | yes | no |
| Muse | yes | yes (`modelId`, `SUBAGENT_ROLES`, else `parent_model`) | yes (`reasoningEffort`, `SUBAGENT_ROLES`, catalog `defaultReasoningEffort`, else parent) |
| Antigravity | yes | yes (`invoke_subagent` `Model`/`TypeName` (`browser` -> `flash`, others -> `inherit`), confirmed from `<brain>/<cid>/.system_generated/logs/transcript.jsonl` via `O_NOFOLLOW`; preserved across `send_message`, `manage_subagents`, and parked hosts) | yes (effective session/catalog `default_efforts`) |

**4.5.5 Bare /name answer.** `/name` alone changes nothing and answers in one bubble, like `/usage`, with the session's
current name (`**Name**` in Strong over `<name>` or `ui_text.session_unnamed`, "new session", when the session has no
name; R144). `/name <text>` sets the name and `/name clear` clears it, each writing nothing (R143).

## 4.6 Visibility and hide mode

**Always left out:** a tool line starting with a `hidden_tool_prefixes` entry; every tool line with `show_tools` off; a
notice containing a `hidden_notice_fragments` entry (at most 32 strings of 1 to 256 bytes); every notice with
`show_notices` off. Never a switch notice.

**Hide mode** leaves out AI-to-AI talk and chatter for every AI tab at once (R097, R098). It is on when nothing is saved
or the saved file cannot be read (fixed), kept across launches in `hide-mode.txt` in the window's home (header "nexus
hide mode 1", then "hide" or "show", fixed). Hidden: entries whose kind is in `hide_mode.kinds` ("tool", "bus" or
"notice"; "ai" and "person" refused) and notices containing a `hide_mode.notice_fragments` entry. Kept whatever `kinds`
says: AI text, the person's messages, entries marked `answer`, compactions, switches. The out-of-credits bubble,
"Compacting…", the problem line, the sign-in caption and the cut line are not entries and show in both modes.

**Peer talk** (`hide_mode.peer_talk` `"show"`, stock since v1.0.42; R254, refining R099): peer entries marked `peer` draw
by `hide_mode.kinds` (stock `["tool", "bus"]`), so incoming bus messages and tool calls hide while the AI's own white
prose (completed and growing) stays visible so the person can see the AI acting on and discussing peer messages. When
explicitly set to `"fold"`, entries marked `peer` show nothing at all (no line, no count, no gap; arriving peer text
never draws) except the AI's text that ends a peer turn with a question (its last non-blank line ends with `"?"` or a
full-width question mark, fixed), shown once the turn is over; until that is known, nothing after it is laid out.

**On toggle** each scrolled-up AI tab keeps the entry at its top, as far into it (if now hidden, the first shown entry
after it); at the end it stays at the end. Unmeasured single-entry non-tool item heights in `itemsOf()` are backfilled from heights measured later in the other mode (adjusting for `kItemContinuesReply` gap differences when column widths match within `1 px`), and live `transcriptStyle` changes clear `view.hiddenItems` alongside `view.items`, guaranteeing `0.00 px` vertical or horizontal movement across Command-H toggles when nothing visible comes or goes (R258). No flicker; the find count is recounted.

## 4.7 Find: what matches

The find bar opens only on AI tabs. Build this: find matches only what shows: nothing in an entry left out in the
current mode (under `"show"`, visible peer AI prose matches while hidden bus/tool entries do not; under `"fold"`,
peer talk folded away is excluded too). Per entry it searches: for a bus message its label line and body; for a
tool line its shown label (build this: the label, never the raw text); with Markdown off, the raw text; otherwise each
parsed paragraph's list marker, table cells and runs, without the quote bar.

- Bytes compared, case folded for ASCII A to Z only (fixed); matches do not overlap; an empty query matches nothing.
  The query is cut at 256 bytes (fixed) on a character boundary. Counting stops at 100 000 (fixed) and appends `"+"` (`100000+`) to `{total}`.
- A new query starts on the newest match. Next goes newer and wraps from newest to oldest; previous goes older and
  wraps the other way. When the transcript changes, the cursor stays on its match; if gone, on the next later match,
  else the newest.
- Counting is spread over frames, 48 KiB of entries a frame (fixed), newest first.
- Matches in laid-out items are backed `ui_colors.find_match`, the current one `ui_colors.find_current`. When the
  current match's item is out of view, the view scrolls so the item's top sits a third of the view down (fixed), then
  reveals its line.

## 4.8 Whole-window lone lines

One short line centred across and down the whole window, not the area under the strip (R101), in a layer with no dim.
Except `connecting`, each is a caption bubble (fill `transcript_style.fill`, caption padding, radius) holding centred
Body text.

| Line | When | Words, look | Tone |
|---|---|---|---|
| `connecting` | the sprint tab has no page and the window still connects | `ui_text.connecting_label`, Title at `ui_style.connecting_text_size`, line height `display_line_height`, `ui_colors.connecting_ink` pulsing with the caret (08), no bubble | notice |
| `dashboard_failed` | the sprint tab has no page | `ui_text.dashboard_failed` if the load failed, else `dashboard_unavailable` (R100) | notice |
| `dashboard_status` | under `dashboard_failed` while the link has a status | centred 1.5 lines below the middle, 3 lines tall (fixed), BodySmall | status |
| `terminal_problem` | a terminal tab whose shell cannot run (Windows without WSL2) | the terminal's problem | notice |
| `no_tabs` | no tabs and no refusal card | the window's notice | status |

A quiet but connected link draws no status line; the Disconnected card says it (part 07).

## 4.9 Platforms

macOS, Linux, Windows: as above. iOS and Android: with `ui_flags.mobile_full_width_replies` on, `reply_width` and
`person_bubble_max_percent` both become 100 (R073); balancing still applies; tables stretch edge to edge (4.4.6). A
finger's drag scrolls and never selects; a double tap selects and quotes (R015, part 08).

## 4.10 Keys

Every transcript action has a keyboard path; the pointer is a second way (R019). "Command" is Alt on Linux and
Windows. Bindings are part 10's.

| Action | Key | Binding |
|---|---|---|
| Page up / down | PageUp / PageDown | `transcript_scroll_keys` |
| To oldest / newest | Command-Option-Up / Down, and Control-Up / Down (R167) | `transcript_scroll_keys` |
| Copy the last AI message, or the selected one, as Markdown | Command-Shift-C | `copy_message_keys` |
| Copy the transcript selection | Command-C | part 10 |
| Step the selection, drop it, quote it | Shift-Up / Shift-Down, Escape, Enter | `output_selection_keys` |
| Find, next, previous; in the bar next, previous, close | Command-F, Command-G, Command-Shift-G; Enter, Shift-Enter, Escape | `find_keys`, `find_bar_keys` |
| Hide mode on / off | Command-H (R097) | `hide_mode_keys` |

Build this: Shift-Up in an empty prompt starts a selection on the newest block, so no pointer is needed to select.
Build this: the selection steps over every quotable block (AI text, displayed reply images, the person's messages, notices, bus messages, work
groups), and Enter quotes the selected one (including quoting a reply image into the draft as an image, R237) as a double-click would (R064, R065). Opening its links, quoting
one table cell, selecting part of it and toggling its Details have no key (R210, R211; 10.10). The goal
and lone lines are displays and need no key.

## 4.11 Values

Configurable `transcript_style` values (shipped):

| key | value |
|---|---|
| `transcript_style.fill` | "#252525" |
| `transcript_style.ink` / `person_ink` / `notice_ink` / `goal_ink` | "#ffffff" |
| `transcript_style.status_ink` | "#d8d8d8" |
| `transcript_style.bus_ink` / `command_ink` / `switch_email_ink` | "#86c5ff" |
| `transcript_style.panel_fill` | "#15171b" |
| `transcript_style.radius` | 25.2 (0 to 64) |
| `transcript_style.message_inks` | {} |
| `transcript_style.person_bold` | false |
| `transcript_style.sent_outline_width` / `sent_outline_ink` | 0 / 0xffffff |
| `transcript_style.caption_padding_x` / `caption_padding_y` | 14.98 / 8.4 |
| `transcript_style.code_background` / `code_fill` | true / "#303030" |
| `transcript_style.code_padding` / `code_radius` / `code_size_offset` | 6 / 7 / 2 |
| `transcript_style.list_gap_em` / `list_item_gap_lines` | 0.4 / 0.25 |
| `transcript_style.heading_gap_lines` / `lead_gap_lines` | 0.3 / 0.5 |
| `transcript_style.show_notices` / `show_tools` / `markdown` / `conversation_panel` | true |
| `transcript_style.hidden_tool_prefixes` | ["Agent:", "SendMessage:", "mcp__nexus__nexus_bus_send:", "nexus_bus_send:"] |
| `transcript_style.hidden_notice_fragments` | ["'s sign-in was not finished in 10 minutes:", " was signed in in the browser", "Signed in to ", "Signed out of ", "The previous harness session belongs to a different account.", "The previous harness session has no recorded account.", "This reply arrived while your latest message was still awaiting confirmation.", "Reply from background work that began before your message.", "Reply started before delivery of your latest message was confirmed."] |
| `transcript_style.hide_mode.kinds` / `notice_fragments` / `peer_talk` | ["tool", "bus"] / [] / "show" ("show" or "fold") |
| `transcript_style.compaction.running` / `done` | words in part 02 |
| `transcript_style.compaction.merging` / `closed_all` | "Merging" / "Closed all" |
| `transcript_style.compaction.fill` / `outline` / `ink` | "#1479b0" / "#5cb4ef" / "oklch(1 0 0)" |
| `transcript_style.tool_gap` | 8.4 |
| `transcript_style.tool_chevron` / `_size` / `_gap` / `_ink` | false / 16 / 8 / "#d8d8d8" |
| `transcript_style.work_lines` | 3 (1 to 20) |
| `transcript_style.tool_prompts` | {"Bash": "$ ", "Read": ""} |
| `transcript_style.tool_previews` | Read, read_file: "Read {filename}"; Write, write_file: "Write {filename}"; Edit, MultiEdit, NotebookEdit, edit_file: "Edit {filename}"; delete_file: "Delete {filename}"; create_directory: "Create {filename}"; ToolSearch: "Find tool {selection}"; TaskStop: "Stop task"; TaskGet: "Get task"; TaskList: "List tasks"; TaskOutput: "Read task output"; TaskUpdate: "Update task"; TaskCreate: "Create task"; Monitor: "Monitor {tail_file}" |
| `transcript_style.tool_inks` | "#86c5ff" each for Read, Edit, MultiEdit, Write, NotebookEdit, Glob, Grep, LS, read_file, write_file, edit_file, apply_patch, ApplyPatch, list_directory, list_files, search_files, move_file, rename_file, delete_file, create_directory |
| `transcript_style.goal_outline_width`, `goal_padding`, `goal_max_width_fraction`, `goal_max_height_fraction` | 4, 8, 0.3333, 0.3333 |
| `transcript_style.reply_measure` | 160 (1 to 400; supplied by `window.star`) |
| `transcript_style.reply_width` | 66.67 (100 / 1.5; 1 to 100) |
| `transcript_style.link_ink`, `read_path_ink`, `code_ink`, `goal_fill` | unset (fallbacks in the prose) |
| `quote_style.show_marks` / `outline_width` | false / 3 (0 to 12) |
| `ui_style.bubble_padding_x` / `_y`, `bubble_max_percent`, `person_bubble_max_percent` | 29.96 / 21, 66.666667, 50 |
| `ui_style.entry_gap`, `column_inset`, `list_column_em`, `code_line_height`, `quote_line_pitch` | 44.8, 16.8, 0.7, 1.3, 1.2 |
| `ui_style.transcript_selection_opacity`, `credits_outline_width`, `connecting_text_size` | 0.65, 1, 56 |
| `ui_style.table_corner_radius` | 8 |
| `ui_style.table_highlight_radius` / `table_highlight_padding` | 6 / 6 |
| `ui_colors.table_highlight_ink` | "#0c0f13" |
| `transcript_style.person_headings` | "as_prompt" ("as_prompt" or "headings") |

The parser accepts and ignores the retired keys `goal_label`, `goal_gap`, `goal_max_height_percent`,
`goal_min_height`. Other `transcript_style` keys are other parts': `pending_*`, `person_flash_*` (05); `scanner_*` (06);
`modal_outline_width`, `modal_pulse_slowdown`, `disconnected_outline_still` (07); `glyph_*`, `idle_animations`,
`battery_animation_idle_seconds`, `highlight_energy`, `highlight_seconds`, `flash_seconds` (08). Other `ui_style`, `ui_colors`, `ui_text`,
`tab_style`, `prompt_style` and `ui_flags` keys named here: parts 02, 03, 05, 10.

Fixed values not stated in the prose above:

| key | value |
|---|---|
| (fixed) usage cost heading / models block | "Session usage" / "Usage by model" |
| (fixed) usage relabels | "API time", "Elapsed time", "Code changes" |
| (fixed) usage price separator / name gap | "  ·  " / three spaces |
| (fixed) legacy usage grid title / footer / older footer | "Usage" / "Using API Rate" / "Credits available" |
| (fixed) switch and compaction line role | Strong |
| (fixed) out-of-credits line roles | Strong, Body, Body |
| (fixed) bus label role | Meta |
| (fixed) goal radius / outline colour | `prompt_style.radius` / the caret's lamp |
| (fixed) Details open state | per session and entry, not kept across launches |
| (fixed, server policy) /agents words | "Model", "Agents", "Total", "—" (unknown), "No agents at work" |
| (fixed, server policy) /agents effort order | none, minimal, low, medium, high, xhigh, max |
