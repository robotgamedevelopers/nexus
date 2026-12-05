# 3. The transcript column

Types covered: T3 Bubbles, T9 Data cards, B2 Visibility (catalogue in the UI-starlark split notes). This part covers what
stands in an AI tab's output area: every kind of bubble and line, how Markdown in them is drawn, the `/usage` and
`/info` cards, what shows and what is hidden, the window's lone lines, and how the find bar's matching works.

Owned elsewhere, referenced here by key only: glyph characters and fonts (the glyph part), text role sizes and weights
(the typography part), motion curves (the motion part), the state cursor and scanner (the indicator part), the find
bar's look and keys, the prompt and its attachments tray, key bindings, sounds, and the cards and menus.

Every value is written once, in a `| key | value | source |` table. Prose names the key. "Configurable: `key`" means a
fork or a person may change it; the value given is the shipped default.

How the values reach the window: `window.star` `handle("window")` passes `config.json`'s `transcript_style` through
`_transcript_style` (window.star:44), which adds three keys when absent. `src/window_app.cpp` `readTranscriptStyle`
(window_app.cpp:445) resets every field to the C++ default in `src/window_app.h` `TranscriptStyle` (window_app.h:189) and
then reads each key the policy gives. So a key present in `config.json` wins; a key absent from it takes the C++ default.
`ui_style`, `ui_colors` and `ui_text` C++ fallbacks are generated from `config.json` (`cmake/ui_defaults.cmake`), so they
cannot disagree. `quote_style` reaches C++ through the decide hooks `app.quote_width` and `app.quote_marks`
(window.star:873-876, view.cpp:3362-3385).

## 3.1 Value tables

### transcript_style in config.json

| key | value | source |
|---|---|---|
| `transcript_style.fill` | "#252525" | config.json |
| `transcript_style.ink` | "#ffffff" | config.json |
| `transcript_style.person_ink` | "#ffffff" | config.json |
| `transcript_style.notice_ink` | "#ffffff" | config.json |
| `transcript_style.status_ink` | "#d8d8d8" | config.json |
| `transcript_style.bus_ink` | "#86c5ff" | config.json |
| `transcript_style.command_ink` | "#86c5ff" | config.json |
| `transcript_style.switch_email_ink` | "#86c5ff" | config.json |
| `transcript_style.panel_fill` | "#15171b" | config.json |
| `transcript_style.radius` | 25.2 | config.json |
| `transcript_style.message_inks` | {} | config.json |
| `transcript_style.person_bold` | false | config.json |
| `transcript_style.sent_outline_width` | 0 | config.json |
| `transcript_style.pending_outline_width` | 3 | config.json |
| `transcript_style.caption_padding_x` | 14.98 | config.json |
| `transcript_style.caption_padding_y` | 8.4 | config.json |
| `transcript_style.code_background` | true | config.json |
| `transcript_style.code_fill` | "#303030" | config.json |
| `transcript_style.code_padding` | 6 | config.json |
| `transcript_style.code_radius` | 7 | config.json |
| `transcript_style.code_size_offset` | 2 | config.json |
| `transcript_style.list_gap_em` | 0.4 | config.json |
| `transcript_style.list_item_gap_lines` | 0.25 | config.json |
| `transcript_style.heading_gap_lines` | 0.3 | config.json |
| `transcript_style.lead_gap_lines` | 0.5 | config.json |
| `transcript_style.show_notices` | true | config.json |
| `transcript_style.show_tools` | true | config.json |
| `transcript_style.hidden_tool_prefixes` | ["Agent:", "SendMessage:", "mcp__nexus__nexus_bus_send:", "nexus_bus_send:"] | config.json |
| `transcript_style.hidden_notice_fragments[0]` | "'s sign-in was not finished in 10 minutes:" | config.json |
| `transcript_style.hidden_notice_fragments[1]` | " was signed in in the browser" | config.json |
| `transcript_style.hidden_notice_fragments[2]` | "Signed in to " | config.json |
| `transcript_style.hidden_notice_fragments[3]` | "Signed out of " | config.json |
| `transcript_style.hidden_notice_fragments[4]` | "The previous harness session belongs to a different account." | config.json |
| `transcript_style.hidden_notice_fragments[5]` | "The previous harness session has no recorded account." | config.json |
| `transcript_style.hide_mode.kinds` | ["tool", "bus"] | config.json |
| `transcript_style.hide_mode.notice_fragments` | [] | config.json |
| `transcript_style.hide_mode.peer_talk` | "fold" | config.json |
| `transcript_style.compaction.done` | "Compacted" | config.json |
| `transcript_style.compaction.running` | "Compacting…" | config.json |
| `transcript_style.compaction.fill` | "#1479b0" | config.json |
| `transcript_style.compaction.outline` | "#5cb4ef" | config.json |
| `transcript_style.compaction.ink` | "oklch(1 0 0)" | config.json |
| `transcript_style.tool_gap` | 8.4 | config.json |
| `transcript_style.tool_chevron` | false | config.json |
| `transcript_style.tool_chevron_size` | 16 | config.json |
| `transcript_style.tool_chevron_gap` | 8 | config.json |
| `transcript_style.tool_chevron_ink` | "#d8d8d8" | config.json |
| `transcript_style.work_lines` | 3 | config.json |
| `transcript_style.tool_prompts.Bash` | "$ " | config.json |
| `transcript_style.tool_prompts.Read` | "" | config.json |
| `transcript_style.tool_previews.Read` | "Read {filename}" | config.json |
| `transcript_style.tool_previews.read_file` | "Read {filename}" | config.json |
| `transcript_style.tool_previews.Write` | "Write {filename}" | config.json |
| `transcript_style.tool_previews.write_file` | "Write {filename}" | config.json |
| `transcript_style.tool_previews.Edit` | "Edit {filename}" | config.json |
| `transcript_style.tool_previews.MultiEdit` | "Edit {filename}" | config.json |
| `transcript_style.tool_previews.NotebookEdit` | "Edit {filename}" | config.json |
| `transcript_style.tool_previews.edit_file` | "Edit {filename}" | config.json |
| `transcript_style.tool_previews.delete_file` | "Delete {filename}" | config.json |
| `transcript_style.tool_previews.create_directory` | "Create {filename}" | config.json |
| `transcript_style.tool_previews.ToolSearch` | "Find tool {selection}" | config.json |
| `transcript_style.tool_previews.TaskStop` | "Stop task" | config.json |
| `transcript_style.tool_previews.TaskGet` | "Get task" | config.json |
| `transcript_style.tool_previews.TaskList` | "List tasks" | config.json |
| `transcript_style.tool_previews.TaskOutput` | "Read task output" | config.json |
| `transcript_style.tool_previews.TaskUpdate` | "Update task" | config.json |
| `transcript_style.tool_previews.TaskCreate` | "Create task" | config.json |
| `transcript_style.tool_previews.Monitor` | "Monitor {tail_file}" | config.json |
| `transcript_style.tool_inks.Read` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.Edit` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.MultiEdit` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.Write` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.NotebookEdit` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.Glob` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.Grep` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.LS` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.read_file` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.write_file` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.edit_file` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.apply_patch` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.ApplyPatch` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.list_directory` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.list_files` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.search_files` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.move_file` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.rename_file` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.delete_file` | "#86c5ff" | config.json |
| `transcript_style.tool_inks.create_directory` | "#86c5ff" | config.json |
| `transcript_style.goal_outline_width` | 4 | config.json |
| `transcript_style.goal_padding` | 8 | config.json |
| `transcript_style.goal_max_width_fraction` | 0.3333 | config.json |
| `transcript_style.goal_max_height_fraction` | 0.3333 | config.json |
| `transcript_style.goal_ink` | "#ffffff" | config.json |
| `transcript_style.glyph_peak` | 1 | config.json |
| `transcript_style.glyph_seconds` | 0.133333 | config.json |
| `transcript_style.glyph_stagger` | 0.018333 | config.json |
| `transcript_style.person_flash_peak` | 1 | config.json |
| `transcript_style.person_flash_seconds` | 0.15 | config.json |
| `transcript_style.idle_animations` | true | config.json |
| `transcript_style.battery_animation_idle_seconds` | 0 | config.json |
| `transcript_style.modal_outline_width` | 3 | config.json |
| `transcript_style.modal_pulse_slowdown` | 5 | config.json |
| `transcript_style.highlight_energy` | 2.5 | config.json |
| `transcript_style.scanner_nudge_peak` | 1 | config.json |
| `transcript_style.scanner_nudge_seconds` | 0.3 | config.json |
| `transcript_style.scanner_nudge_dark_seconds` | 0.055 | config.json |
| `transcript_style.scanner_count_hold` | 0.25 | config.json |

`modal_outline_width` and `modal_pulse_slowdown` are read by the modal cards; `highlight_energy` by the selected tab's
highlight (view.cpp:1275); the `scanner_*` keys by the state cursor's scanner. They live in `transcript_style` but their
behaviour is described by the cards, tab strip and indicator parts.

### transcript_style keys added by window.star

| key | value | source |
|---|---|---|
| `window.star:_transcript_style["scanner_curve"]` | [[0, 0], [0.5, 1], [1, 0]] | window.star:47 |
| `window.star:_transcript_style["scanner_motion"]` | "ease" | window.star:51 |
| `window.star:_transcript_style["reply_measure"]` | 160 | window.star:56 |

### transcript_style keys with only a C++ default (accepted by the policy, absent from config.json)

| key | value | source |
|---|---|---|
| `transcript_style.reply_width` | 100.0f / 1.5f | src/window_app.h:265 |
| `transcript_style.markdown` | true | src/window_app.h:300 |
| `transcript_style.conversation_panel` | true | src/window_app.h:301 |
| `transcript_style.link_ink` | unset (falls back to `tab_style.selected_fill`) | src/window_app.h:195 |
| `transcript_style.read_path_ink` | unset (falls back to `link_ink`) | src/window_app.h:195 |
| `transcript_style.code_ink` | unset (falls back to the run's plain ink) | src/window_app.h:195 |
| `transcript_style.sent_outline_ink` | 0xffffff | src/window_app.h:222 |
| `transcript_style.pending_dash_seconds` | 2 | src/window_app.h:203 |
| `transcript_style.pending_text_pulse` | 0.10f | src/window_app.h:204 |
| `transcript_style.pending_text_seconds` | 2.8f | src/window_app.h:204 |
| `transcript_style.goal_fill` | unset (falls back to `panel_fill`, then `tab_style.fill`) | src/window_app.h:216 |
| `transcript_style.highlight_seconds` | 4 | src/window_app.h:268 |
| `transcript_style.flash_seconds` | 0.22f | src/window_app.h:268 |
| `transcript_style.scanner_ink` | unset | src/window_app.h:267 |
| `transcript_style.scanner_pause` | 0.1f | src/window_app.h:271 |
| `transcript_style.scanner_ease` | 1.f / 30 | src/window_app.h:271 |
| `transcript_style.scanner_fade` | 0.17f | src/window_app.h:271 |
| `transcript_style.scanner_gap` | 0.15f * style::kU | src/window_app.h:272 |
| `transcript_style.scanner_seconds` | 1.5f | src/window_app.h:273 |
| `transcript_style.scanner_peak` | 3 | src/window_app.h:273 |
| `transcript_style.scanner_pulse_floor` | 0.12f | src/window_app.h:273 |

Retired keys the parser still accepts and ignores: `goal_label`, `goal_gap`, `goal_max_height_percent`,
`goal_min_height` (window_app.cpp:468-476, 626-634).

### quote_style

| key | value | source |
|---|---|---|
| `quote_style.show_marks` | false | config.json |
| `quote_style.outline_width` | 3 | config.json |

Accepted range of `quote_style.outline_width`: 0 to 12 points (view.cpp:3381); outside it the C++ default is kept.

### ui_style, ui_colors and ui_text values the transcript alone uses

| key | value | source |
|---|---|---|
| `ui_style.bubble_padding_x` | 29.96 | config.json |
| `ui_style.bubble_padding_y` | 21 | config.json |
| `ui_style.bubble_max_percent` | 66.666667 | config.json |
| `ui_style.person_bubble_max_percent` | 50 | config.json |
| `ui_style.entry_gap` | 44.8 | config.json |
| `ui_style.column_inset` | 16.8 | config.json |
| `ui_style.list_column_em` | 0.7 | config.json |
| `ui_style.code_line_height` | 1.3 | config.json |
| `ui_style.quote_line_pitch` | 1.2 | config.json |
| `ui_style.pending_dash_length` | 3 | config.json |
| `ui_style.pending_dash_gap` | 2 | config.json |
| `ui_style.transcript_selection_opacity` | 0.65 | config.json |
| `ui_style.glyph_birth_spacing` | 0.008 | config.json |
| `ui_style.credits_outline_width` | 1 | config.json |
| `ui_style.connecting_text_size` | 56 | config.json |
| `ui_colors.credits_fill` | "#831a18" | config.json |
| `ui_colors.credits_outline` | "#ea3d38" | config.json |
| `ui_colors.credits_ink` | "#ffffff" | config.json |
| `ui_colors.switch_fill` | "#1479b0" | config.json |
| `ui_colors.switch_outline` | "#5cb4ef" | config.json |
| `ui_colors.switch_ink` | "#ffffff" | config.json |
| `ui_colors.find_match` | "#5c4a12" | config.json |
| `ui_colors.find_current` | "#c77a1a" | config.json |
| `ui_colors.connecting_ink` | "#ffffff" | config.json |
| `ui_text.credits_out` | "Out of credits" | config.json |
| `ui_text.credits_resets_at` | "Resets at {weekday} {day} {month}, {hour12}:{minute} {ampm}" | config.json |
| `ui_text.bus_label` | "message from {sender}" | config.json |
| `ui_text.show_details` | "Details" | config.json |
| `ui_text.hide_details` | "Hide details" | config.json |
| `ui_text.cut_prompt` | "{omitted} of {given} bytes were left out: the prompt holds 32 KB." | config.json |
| `ui_text.image_more` | "[More images not shown: one reply shows at most {count}.]" | config.json |
| `ui_text.image_named` | "{alt} ({path})" | config.json |
| `ui_text.image_no_session` | "[Image not shown: {image}: this tab has no session yet.]" | config.json |
| `ui_text.image_waiting` | "[Image {image}: asking the server for it.]" | config.json |
| `ui_text.image_not_shown` | "[Image not shown: {image}: {reason}.]" | config.json |
| `ui_text.image_undecodable` | "it did not decode ({status})" | config.json |
| `ui_text.connecting_label` | "Connecting to nexus" | config.json |
| `ui_text.dashboard_failed` | "Dashboard unavailable" | config.json |
| `ui_text.dashboard_unavailable` | "this build has no dashboard" | config.json |

Values used here but owned by other parts (key only): `ui_style.line_pitch`, `ui_style.body_size`,
`ui_style.footer_padding`, `ui_style.output_border_width`, `ui_style.prompt_markup_opacity`,
`ui_style.display_line_height`, `ui_style.bold_weight`, `ui_style.tool_size`, `ui_style.tool_pitch`,
`ui_colors.output_border`, `tab_style.fill`, `tab_style.selected_fill`, `prompt_style.width`, `prompt_style.border`,
`prompt_style.caret_ink`, `prompt_style.ink`, `prompt_style.radius`, `prompt_style.selection`,
`prompt_style.padding_x`, `message_card.email_weight` (the Strong role's weight), `ui_flags.mobile_full_width_replies`.

### C++ constants

| key | value | source |
|---|---|---|
| `const:src/view.cpp:891:code-hanging-indent-em` | 2 | src/view.cpp:891 |
| `const:src/reply_images.h:56:images-per-reply` | 8 | src/reply_images.h:56 |
| `const:src/view.cpp:3018:reply-image-max-height` | 480 * k() | src/view.cpp:3018 |
| `const:src/view.cpp:1630:image-corner-cap` | std::min(width, height) / 4 | src/view.cpp:1630 |
| `const:src/view.h:576:sent-pictures-kept` | 32 | src/view.h:576 |
| `const:src/view.cpp:4665:non-AI-image-text` | alt + " " + "(" + path + ")" | src/view.cpp:4665 |
| `const:src/view.cpp:3204:balance-long-run-lines` | run > 4 | src/view.cpp:3204 |
| `const:src/view.cpp:3243:balance-narrowest` | std::max(longest - 0.5f, innerCap / 2) | src/view.cpp:3243 |
| `const:src/view.cpp:3245:balance-long-run-stride` | (innerCap - narrowest) / 100 | src/view.cpp:3245 |
| `const:src/view.cpp:3246:balance-most-tries` | 128 | src/view.cpp:3246 |
| `const:src/view.cpp:3258:balance-long-run-tail-allowance` | 0.4f | src/view.cpp:3258 |
| `const:src/view.cpp:3259:balance-last-line-weight` | 3 | src/view.cpp:3259 |
| `const:src/view.cpp:3265:balance-step-px` | 0.5f | src/view.cpp:3265 |
| `const:src/view.cpp:3270:balance-spare-px` | 1.f | src/view.cpp:3270 |
| `const:src/reply_orphan.h:118:orphan-max-share` | 0.5f | src/reply_orphan.h:118 |
| `const:src/reply_orphan.h:122:orphan-spare-px` | 1.f | src/reply_orphan.h:122 |
| `const:src/view.cpp:5074:tool-line-slack-px` | 2 | src/view.cpp:5074 |
| `const:src/chat_markdown.cpp:387:growing-link-text-bound` | 200 | src/chat_markdown.cpp:387 |
| `const:src/view.cpp:2941:glyph-light-chunks` | 16 | src/view.cpp:2941 |
| `const:src/view.h:243:piece-entry-bytes` | 6 * 1024 | src/view.h:243 |
| `const:src/view.h:1100:prompt-bytes` | 32 * 1024 | src/view.h:1100 |
| `const:src/view.cpp:9228:cut-number-group-separator` | ',' | src/view.cpp:9228 |
| `const:src/transcript_find.h:40:kMaxQueryBytes` | 256 | src/transcript_find.h:40 |
| `const:src/transcript_find.h:41:kMaxMatches` | 100000 | src/transcript_find.h:41 |
| `const:src/view.h:288:kFindUnitBytes` | 48 * 1024 | src/view.h:288 |
| `const:src/view.cpp:5318:find-reveal-fraction` | viewport / 3 | src/view.cpp:5318 |
| `const:src/tab_order.cpp:645:hide-mode-default` | true | src/tab_order.cpp:645 |
| `const:src/tab_order.cpp:193:hide-mode-file-header` | "nexus hide mode 1" | src/tab_order.cpp:193 |
| `const:src/view.cpp:8361:lone-line-second-offset` | view.extent.y / 2 + 1.5f * line | src/view.cpp:8361 |
| `const:src/view.cpp:8361:lone-line-second-height` | 3 * line | src/view.cpp:8361 |
| `const:src/view.cpp:76:usage-cost-heading` | "Session usage" | src/view.cpp:76 |
| `const:src/view.cpp:85:usage-cost-models` | "Usage by model" | src/view.cpp:85 |
| `const:src/view.cpp:100:usage-relabel-api` | "API time" | src/view.cpp:100 |
| `const:src/view.cpp:101:usage-relabel-wall` | "Elapsed time" | src/view.cpp:101 |
| `const:src/view.cpp:102:usage-relabel-changes` | "Code changes" | src/view.cpp:102 |
| `const:src/view.cpp:107:usage-price-separator` | "  ·  " | src/view.cpp:107 |
| `const:src/view.cpp:111:usage-cost-name-gap` | "   " | src/view.cpp:111 |
| `const:src/view.cpp:4550:usage-grid-title` | "Usage" | src/view.cpp:4550 |
| `const:src/view.cpp:4530:usage-grid-footer` | "\nUsing API Rate" | src/view.cpp:4530 |
| `const:src/view.cpp:4531:usage-grid-legacy-footer` | "\nCredits available" | src/view.cpp:4531 |

Glyphs used in the transcript, by key only (the glyph part owns their characters): the list bullet
`const:src/chat_markdown.cpp:95`, the task boxes `const:src/chat_markdown.cpp:98`, the thematic break
`const:src/chat_markdown.cpp:77`, the quote bar marker `const:src/chat_markdown.cpp:45`, the quote marks
`const:src/view.cpp:4691` and `const:src/view.cpp:4867`, the goal's ellipsis `const:src/view.cpp:6597`, the scanner
overflow `const:src/view.cpp:5628`.

## 3.2 The column

### Conversation panel

The output area is one scrolling column. With `transcript_style.conversation_panel` on (the C++ default) it is a panel:
`prompt_style.width` percent of the window wide, centred, filled with `transcript_style.panel_fill` (else
`tab_style.fill`), outlined inside its edge in `ui_colors.output_border` at `ui_style.output_border_width`, corners
`transcript_style.radius`, `ui_style.footer_padding` below the tab strip (view.cpp:326-345, 525-541). When its content
is taller than the area the panel meets the strip's divider and its two upper corners go square (view.cpp:5166-5177).
Inside, the panel is padded `ui_style.bubble_padding_y` at the top, `ui_style.bubble_padding_x` at the right, the
caret's inset at the bottom and the prompt's left edge inset at the left (view.cpp:363-367), so the AI's text, the
scanner's first cell and the prompt's text share one left edge (docs/policy.md "One left edge, one right edge").
With the panel off, the column has `ui_style.column_inset` at its top and no fill.

Items stand `ui_style.entry_gap` apart (view.cpp:645). The view follows the newest item while it is at the end and holds
still when scrolled up (view.cpp:5190-5197). Only items in sight, plus a screen either side, are laid out; spacers
stand for the rest (view.cpp:5199-5204). An AI entry longer than `const:src/view.h:243:piece-entry-bytes` is laid out
in pieces once it comes into sight; this changes nothing visible.

The order down the column, top to bottom (view.cpp:5161-5694):
1. the transcript's items (entries, or runs of tool lines);
2. the AI's reply still growing;
3. the "Compacting…" bubble, while the harness compacts;
4. the problem line;
5. the sign-in caption;
6. the cut line;
7. the out-of-credits bubble;
8. the state cursor or scanner row (indicator part);
9. the person's prompts the server still queues, then those being sent, then the held bubble.

When anything of item 9 shows, or the last entry is the person's, the scanner row is lifted out of the flow and drawn
under the bubbles (view.cpp:5517-5541).

### Text tones

Each bubble's text takes one of four tones; the kit's theme maps them to colours (view.cpp:892-895, 9053-9056):

| Tone | Colour key | Used by |
|---|---|---|
| chat | `transcript_style.ink` | the AI's text, tables, the switch, compaction and credits lines (each re-inked) |
| person | `transcript_style.person_ink` | the person's bubbles |
| notice | `transcript_style.notice_ink` | notices, problem line, sign-in caption, cut line, lone lines |
| status | `transcript_style.status_ink` | tool lines, image waiting lines, the dashboard status line |

## 3.3 Bubble kinds

Every kind below uses `transcript_style.radius` for its corners (scaled with the text scale). "Caption geometry" means:
block, at most `transcript_style.reply_width` percent wide, padded `transcript_style.caption_padding_y` above and
below and `transcript_style.caption_padding_x` at the sides (view.cpp:439-445). "Bubble geometry" means padded
`ui_style.bubble_padding_y` / `ui_style.bubble_padding_x` (view.cpp:429-436).

### Person bubble

- What: a message the person sent (entry kind Person).
- Where: right edge of the column (Part::Entry aligns to the end, view.cpp:672-675); in the panel its right margin lines
  it up with the prompt's caret inset (view.cpp:373-376).
- Look: bubble geometry, at most `ui_style.person_bubble_max_percent` percent wide; fill `transcript_style.fill`; text
  Body role (Strong when `transcript_style.person_bold`) in `transcript_style.person_ink`. A message whose exact text is a
  key of `transcript_style.message_inks` takes that ink (view.cpp:4466-4469). An outline of
  `transcript_style.sent_outline_width` in `transcript_style.sent_outline_ink` is drawn when the width is above 0; the
  shipped width draws none (view.cpp:566-572). Markdown is drawn with the person's line feeds kept.
- Width: balanced (section 3.5).
- Images the message carried stand above it as their own bubbles (section 3.4, "Sent pictures"). A message of images
  alone makes no text bubble.

### Queued and sending bubbles (sent look)

Prompts the server holds unread (`tab.queue`) and prompts this window is sending (`view.outgoing`) draw exactly as a
person bubble, at the column's foot (view.cpp:5675-5693). Owner rule, AGENTS.md "Prompts and sending" (LOCKED, Glenn,
2026-12-02): "an extra state was invented for the bubble" was a mistake, and there are exactly two looks, queued and
sent.

### Held bubble (pending look)

- What: text the person pressed Enter on, not yet sent (`tab.held`). One bubble, below everything.
- Look: the person bubble's box and fill, its text balanced; a dashed outline inside the bubble's edge
  `transcript_style.pending_outline_width` wide in `prompt_style.caret_ink`; dash length `ui_style.pending_dash_length`
  times the width, gap `ui_style.pending_dash_gap` times the width (view.cpp:897-916, 5655-5671). With width 0 no outline.
- Motion keyed here: the dashes march one whole dash-and-gap pattern every `transcript_style.pending_dash_seconds`, in 64 steps (0 stops them),
  and the text's brightness dips by up to `transcript_style.pending_text_pulse` on a raised-cosine cycle of
  `transcript_style.pending_text_seconds` (view.cpp:5658-5671). Both run only while `transcript_style.idle_animations`
  allows (reduced motion and the battery rule stop them, view.cpp:1268-1273). Curves: motion part.
- AGENTS.md (Prompts and sending): "It sits above the prompt with an orange dashed, marching outline, not sent."

### Sent flash and glyph birth (looks)

- Sent flash: a person entry just sent is drawn brighter, decaying over `transcript_style.person_flash_seconds`, peak
  `transcript_style.person_flash_peak` clamped to the display's HDR headroom (view.cpp:4997-5007, 5898-5901,
  5929-5931). It is recorded only when `person_flash_peak` is above 1 and reduced motion is off. With the shipped peak
  it never shows.
- Glyph birth: new AI text is lit brighter, in up to `const:src/view.cpp:2941:glyph-light-chunks` chunks staggered by
  `ui_style.glyph_birth_spacing` per byte up to `transcript_style.glyph_stagger`, fading over
  `transcript_style.glyph_seconds`, peak `transcript_style.glyph_peak` clamped to the headroom (view.cpp:2907-2956).
  Skipped when the peak or the headroom is at most 1, or reduced motion is on. With the shipped peak it never shows
  (docs/ui-configuration.md: "New AI text has no HDR flash by default (`glyph_peak: 1`)").

### Reply (the AI's text)

- What: entry kind AI, and the text still growing.
- Where: left edge. No fill, no padding: the text stands on the panel (Part::AssistantMessage has no decoration,
  view.cpp:356-362). Width `transcript_style.reply_width` percent of the column.
- Text: Markdown (section 3.4), chat tone. Prose wraps at the measure:
  `min(reply_measure × 0.5 × body em, (column − panel padding) × reply_width / 100 − indent)` (view.cpp:3029-3038).
  Code blocks, tables and images keep the full reply width. The first line is seated on the reply's top edge
  (seatReply, view.cpp:4273-4347).
- Orphans: a paragraph whose last line would be one word no wider than `const:src/reply_orphan.h:118:orphan-max-share`
  of the line, after a line of two or more words, breaks one word earlier when the pair fits with
  `const:src/reply_orphan.h:122:orphan-spare-px` to spare (reply_orphan.h:83-124). Not applied to code blocks, to the
  growing reply's last paragraph, or to a paragraph cut between pieces.
- Joined: an AI entry the server marked `continues` after an AI item, with nothing shown between, draws in that item as
  one text (view.cpp:2479-2491); the growing text joins the same way (view.cpp:5341-5345).
- Growing: drawn after the transcript, one label per paragraph. A trailing `[` link still arriving is held back until it
  closes, unless its text passes `const:src/chat_markdown.cpp:387:growing-link-text-bound` bytes or a blank line
  follows (chat_markdown.cpp:385-399). It joins the transcript when its block ends (AGENTS.md AI tabs: "The AI's reply
  streams").

### Notice (caption bubble)

- What: entry kind Notice that is not a switch or a compaction: answers to commands, refusals, `Shown` driver messages.
- Look: caption geometry, fill `transcript_style.fill`, left edge, Markdown with line feeds kept, notice tone in
  `transcript_style.notice_ink` (view.cpp:4459-4462).
- A notice with technical detail (`Entry::detailStart`) shows its plain part and a kit button `ui_text.show_details`;
  pressed, the whole text and `ui_text.hide_details` (view.cpp:1992-2010). The state is per tab and entry.
- A notice carrying `accountEmailEnd` that is not a switch line draws as one Body status-tone label (view.cpp:4897-4917).
- AGENTS.md Display (Glenn, 2026-12-04, of server lines in the conversation: "remove arll these, log only."): the server
  writes nothing of its own into a conversation; only answers, refusals and the owner's bubbles reach it.

### Problem line (caption)

`view.problem`: why a prompt was not sent, a command's local answer, a link or upload failure. One caption bubble with
the notice look under the transcript (view.cpp:5385-5387). Several notices of one key press are joined by line feeds
(view.cpp:5933-5940). It clears on the next key (section 3.7).

### Sign-in caption

While no sign-in card shows, the selected session's sign-in feedback text, if any, is one more caption bubble with the
notice look (view.cpp:5388-5391). It ends on the person's next key in the tab (frame_host.cpp:2717).

### Cut line

When pasted or quoted text was cut to fit `const:src/view.h:1100:prompt-bytes`, one caption bubble on the tab it was cut
on, Body role, notice tone, words `ui_text.cut_prompt` with `{omitted}` and `{given}` in bytes grouped by threes with
`const:src/view.cpp:9228:cut-number-group-separator` (view.cpp:9223-9235, 9259-9270, 5394-5396). The transcript scrolls
to its end to show it. (A second copy, `cutLine`, view.cpp:9237, formats with the compiled `UiText{}` instead of the
policy's words; no window code calls it.)

### Switch bubble

- What: the server's account-switch notice, "Switched to <email> (<label>)" or "Switched to <label>" (`switchLine`,
  model.h:50-58).
- Look: caption geometry; fill `ui_colors.switch_fill`; outline inside the edge `ui_style.credits_outline_width` in
  `ui_colors.switch_outline`; one line, Strong role, in `ui_colors.switch_ink`: "Switched to <email>", the label in
  parentheses dropped, or "Switched to <label>" with no email (view.cpp:584-593, 4986-4989).
- Always shown, in hide mode too, whatever `show_notices` or `hidden_notice_fragments` say (view.cpp:3880).
- A run of switches with nothing shown between them is one bubble, the latest (view.cpp:2522-2541). Glenn, 2026-12-01:
  "can you make them just a status notification that replaces the previous one, not stacking like this?"
- credits_bubble.h quotes Glenn, 2026-11-30: "light blue, bold white text", "Switched to <account email>".

### Compaction bubble

- What: an entry the server marked `compaction` ("Compacted"), and, while the harness compacts with no reply growing,
  one bubble at the foot ("Compacting…").
- Look: caption geometry; fill `transcript_style.compaction.fill`; outline `ui_style.credits_outline_width` in
  `transcript_style.compaction.outline`; one line, Strong role, in `transcript_style.compaction.ink`; words
  `transcript_style.compaction.done` or `transcript_style.compaction.running` (view.cpp:594-603, 4971-4985, 5375-5384).
  Colours accept "oklch(L C H)" or "#rrggbb"; words at most 64 bytes, one line (window_app.cpp:555-582).
- Two in a row are one bubble; when a compaction entry is the last item and the harness compacts again, that bubble's
  words become `running` instead of a second bubble (view.cpp:4977-4984, 5377-5383).
- Shown in hide mode (`hideModeKeeps`, view.h:296-298). Glenn, 2026-12-01: "Can we have compacting as a green bubble?",
  "bold white text"; 2026-12-04, of its colour: "it's \"the ai\"" (window_app.h:286-290).

### Out-of-credits bubble

- What: the session's state while the server says its account is out of credits. Never an entry; drawn at the foot, in
  hide mode too; never stacks; gone when the credits come back (view.cpp:5397-5411; credits_bubble.h).
- Look: caption geometry, left edge; fill `ui_colors.credits_fill`; outline `ui_style.credits_outline_width` inside the
  edge in `ui_colors.credits_outline` (view.cpp:573-583). Up to three lines in `ui_colors.credits_ink`:
  `ui_text.credits_out` in the Strong role; the account that ran out (email, else name) in Body, when the server named
  one; the reset line `ui_text.credits_resets_at` in Body, in local time with `clock` names, when the harness gave a time.
- No state cursor is drawn while out (indicator part).
- Owner rules (AGENTS.md AI tabs; Glenn, 2026-11-30): "It is important to show a dark red bubble "Out of credits" with
  bold white text when an AI is out of credits.", "This is a regular output bubble, align left.", "but you can outline it
  thin with a nice red outline if you want.", of the reset line "This part should not be bold.", "Please make the email
  address the second line in the middle, not bold.", "I don't need to see a red cursor when out of credits. No cursor is
  fine." and "If I go "/clear" it should clear everything, but then put the "Out of credits" bubble there".

### Bus message

- What: entry kind Bus, a message between AIs; text is the sender, a line feed, the body.
- Look: bubble geometry, at most `ui_style.bubble_max_percent` percent wide, fill `transcript_style.fill`, left edge
  (view.cpp:4937-4953). First line `ui_text.bus_label` with `{sender}`, Meta role, in `transcript_style.bus_ink`; then
  the body, Markdown, every run (links too) in `transcript_style.bus_ink` (view.cpp:4797). Always whole: no fold.
- Owner (AGENTS.md AI tabs, Glenn, 2026-11-29): "I would like AI messages sent between them just to show up in full. I
  don't want to see the expandable summary OK?" and "You can keep them all in blue text now."

### Tool line and work group

- What: entry kind Tool, "<tool>: <summary>". Consecutive tool entries are one item, a work group (view.cpp:2500-2510).
- Look: a box with fill `transcript_style.fill`, caption padding, at most `transcript_style.reply_width` wide, left
  edge; lines `transcript_style.tool_gap` apart; Mono role (`ui_style.tool_size`, `ui_style.tool_pitch`), status tone
  (view.cpp:476-487, 699-704, 5052-5084).
- Shows only the latest `transcript_style.work_lines` lines (clamped 1 to 20, view.cpp:5087-5089). Each line never
  wraps: cut at the last whole character that fits the room (reply share less padding, chevron and
  `const:src/view.cpp:5074:tool-line-slack-px`), with no mark (view.cpp:5069-5075, 5115).
- Label (view.cpp:5092-5104, 156-167): a `transcript_style.tool_previews` entry for the tool gives a fixed label whose
  `{filename}` is the path's last component, `{tail_file}` the file of a `tail` command, `{selection}` the text after
  "select:"; else a `transcript_style.tool_prompts` entry replaces "<tool>: " with its prefix; else the raw line.
- Ink (view.cpp:5117-5121): `transcript_style.tool_inks[tool]`; else, for Read, `read_path_ink` then `link_ink` then
  `tab_style.selected_fill`; else `transcript_style.command_ink`; with no command ink, `ink` for a tool with a prompt and
  `status_ink` otherwise. With the shipped keys every tool line is `command_ink` or a `tool_inks` colour.
- http(s) links in the line are drawn in the link ink and open when pressed (view.cpp:5129-5158).
- Chevron: with `transcript_style.tool_chevron` on, an icon `tool_chevron_size` wide in `tool_chevron_ink` at the box's
  top left, text inset by size plus `tool_chevron_gap`. Shipped off.
- A click opens nothing; a double-click on any line quotes the whole group (view.cpp:5076-5083). AGENTS.md AI tabs
  (Glenn, 2026-11-30): "I did not ask for or want a popup."

### Image line

The one-line stand-in for an image an AI reply names (section 3.4, "Images"): BodySmall role, wrapping, selectable
(view.cpp:2959-2996).

| State | Words | Tone |
|---|---|---|
| reply already showed `images-per-reply` images | `ui_text.image_more` (once, with `{count}`) | notice |
| tab has no session | `ui_text.image_no_session` | notice |
| asking the server | `ui_text.image_waiting` | status |
| server refused | `ui_text.image_not_shown` with the server's reason | notice |
| did not decode | `ui_text.image_not_shown` with `ui_text.image_undecodable` | notice |

`{image}` is the path, or `ui_text.image_named` when the image has alt text.

### Goal overlay

- What: the active goal of the shown AI tab's session (`view.goal`), only on AI tabs (view.cpp:6464-6468).
- Where: fixed over the output area, centred across it, `ui_style.footer_padding` below the panel's top at rest (the
  same place when the panel is flush), above the bubbles and below popups (view.cpp:6506-6524).
- Look: the goal's text alone, bold (`ui_style.bold_weight`), Body size and line height, centred line by line, in
  `transcript_style.goal_ink`; padded `transcript_style.goal_padding`; outline `transcript_style.goal_outline_width` in
  the prompt caret's lamp colour with its glow; corners `prompt_style.radius`; fill `transcript_style.goal_fill`, else
  the panel's fill (view.cpp:6527-6564). At most `goal_max_width_fraction` of the area wide and
  `goal_max_height_fraction` tall; a longer goal is cut to the longest start that fits, ended with
  `const:src/view.cpp:6597` (view.cpp:6573-6598). It takes no pointer input.
- AGENTS.md / window.star (Glenn, 2026-12-02): "show goal is not needed.... it's on the screen dummy."

### Sent pictures

Images the person pasted and sent stand in the message's entry above its text bubble, each its own bubble: no fill,
corners `transcript_style.radius` capped by `const:src/view.cpp:1630:image-corner-cap`, one `ui_style.footer_padding`
apart and above the text, right-aligned, as wide as a person bubble at its widest where the pixels allow, ratio kept,
at most `const:src/view.cpp:3018:reply-image-max-height` tall (view.cpp:3014-3022, 3321-3358). The window keeps
`const:src/view.h:576:sent-pictures-kept` of them; older messages show their marker text. AGENTS.md Display (Glenn,
2026-12-03): "I don't want the image surrounded by a bubble." / "Just make the image the bubble (no grey). rounded
edges are good."

## 3.4 Markdown

Configurable: `transcript_style.markdown` (C++ default on). Off, every message is one plain label (view.cpp:4521-4524).
On, text is parsed with task lists, tables and autolinks; raw HTML is escaped; destinations are the parser's safe set
(chat_markdown.cpp:162-172). The person's, notices' and bus text keep their line feeds; the AI's soft breaks become
spaces (view.cpp:4573, chat_markdown.cpp:123-124). A message that parses to one plain paragraph is one label.

Blocks stand one `ui_style.line_pitch` apart (view.cpp:712-717), except: after a heading (or a paragraph that is all
Strong) the gap is `transcript_style.heading_gap_lines` line pitches; a plain paragraph leading into a list is
`transcript_style.lead_gap_lines` (chat_markdown.cpp:312-320, view.cpp:4640-4652). Owner (window_app.h:276, Glenn,
2026-12-03): "I dislike the big spaces between the headings and the bulleted lists".

### Headings

Level 1 is the Title role; levels 2 to 6 the Heading role (chat_markdown.cpp:48-49). Sizes and weights: typography part.

### Emphasis

Emphasis is italic at the weight of the text around it; strong is the Strong role; strong emphasis is bold italic
(view.cpp:4808-4813).

### Inline code

The monospace family at the Mono size plus `transcript_style.code_size_offset`, line height `ui_style.code_line_height`
times its size, padded `transcript_style.code_padding` at each side; with `transcript_style.code_background` on, filled
`transcript_style.code_fill` with corners `transcript_style.code_radius` (view.cpp:3460-3493). Ink
`transcript_style.code_ink` where set, else the text's own.

### Code blocks

Mono role, no fill. Each line's leading spaces and tabs are one span that does not wrap; a line too long for the width
wraps inside its code under a hanging indent of `const:src/view.cpp:891:code-hanging-indent-em` body em
(view.cpp:4829-4876). Code blocks keep the full reply width; the prose measure does not apply (view.cpp:4878-4881).

### Quotes

A quote is a row: a bar, then the quoted paragraphs, no box, fill or outline (view.cpp:3513-3530). The prompt draws its
quotes with the same look (quoteLook).
- Bar: `quote_style.outline_width` points (at least 1 px) wide, round ends, in the link ink (`transcript_style.link_ink`,
  else `tab_style.selected_fill`) (view.cpp:3499-3507).
- Gap from bar to text: the larger of the bar width and half of (`prompt_style.padding_x` less the bar width).
- Text: Body role at the regular weight, in `prompt_style.ink` faded to `ui_style.prompt_markup_opacity`; lines
  `ui_style.quote_line_pitch` times the font size apart; paragraphs inside the quote `list_item_gap_lines` apart
  (view.cpp:3399-3410, 4693-4697).
- Space: one `ui_style.bubble_padding_y` from what stands above and below the quote, not a paragraph's line; in a
  person's bubble a quote at the top or bottom edge stands as far from it as a body line does (view.cpp:3533-3560).
- Marks: with `quote_style.show_marks` on, open and close quote marks in the Heading role and link ink frame the quote
  (view.cpp:4690-4693, 4867). Shipped off.
- Owner (view.cpp:3397, 4785; Glenn, 2026-11-30): "Please do not do quoted text in bold when i double click in my prompt
  window, nor in my bubble after i go enter" and "Less vertical spacing between quote text".

### Lists

A list item is a row: its marker in a fixed gutter, then its text. Markers: ordered "N." or the bullet glyph, plus a
task box glyph for task items (chat_markdown.cpp:91-103). Indent from the reply's edge: body em × (`ui_style.list_column_em`
× the ancestors' marker columns + (depth − 1) × `transcript_style.list_gap_em`); gutter width: body em ×
(`list_column_em` × the marker's columns + `list_gap_em`). Items stand `list_item_gap_lines` line pitches apart
(view.cpp:4710-4725). The marker is outside the text's selection.

### Tables

- Layout: automatic table layout, at most the reply's width, on the start edge (view.cpp:3739-3756). Each cell is padded
  `transcript_style.caption_padding_y` / `caption_padding_x`; rules `ui_style.output_border_width` in
  `prompt_style.border` on the outer edges and between cells (view.cpp:3823-3838).
- Header row (row 0): filled `transcript_style.code_fill`; text in the Strong role (code in MonoStrong)
  (view.cpp:3831, 3854-3857).
- Cells: chat tone, `transcript_style.ink`, links in the link ink; alignment from the Markdown (`:---:` centre, `---:`
  end). Words break only in the columns that must for the table to fit, widest-word column first (view.cpp:3566-3585).
- A double-click in a cell quotes that cell alone (view.cpp:3849-3853).
- iOS and Android (no processes, `NEXUS_PROCESSES` 0): an AI reply holding a table is stretched to the column's full
  width and its tables stand outside the prose column (view.cpp:4581-4594). Desktop: tables share the reply column.

### Links and link schemes

Only `http://` and `https://` destinations become links, written out, autolinked (including `www.`) or through an
entity (chat_markdown.cpp:129-136, 234-239). Any other scheme (`file:`, `mailto:`, a relative path) is drawn as its text,
not a link. A link is drawn in `transcript_style.link_ink`, else `tab_style.selected_fill`; in a bus message, in
`bus_ink`. Pressing a link opens its URL (selection part).

### Images

- `![alt](/absolute/path)`: its own paragraph (chat_markdown.cpp:137-151).
  - In an AI reply: the image the server sends for that path, at most `const:src/reply_images.h:56:images-per-reply` per
    reply, counted across the reply's pieces; past it one `ui_text.image_more` line and nothing more
    (view.cpp:2959-2996). The picture is as wide as the reply's share of the column where its pixels allow (never wider
    than its pixels at the display's ratio), ratio kept, at most `reply-image-max-height` tall, corners as sent pictures,
    left-aligned, no fill (view.cpp:3014-3022). While loading, an empty box of its size; a stand-in line otherwise
    (section 3.3, "Image line").
  - In anything else (the person's, a notice, a bus message): the text `const:src/view.cpp:4665:non-AI-image-text`, Body
    role (view.cpp:4661-4667).
- `![alt](https://...)` or any non-absolute destination: the alt text followed by " (url)" in the paragraph
  (chat_markdown.cpp:151-153).

## 3.5 Sent-bubble balancing

Person, queued, sending and held bubbles are balanced (view.cpp:3088-3285; docs/ui-configuration.md:791). Glenn,
2026-12-02: "what width balances all paras best", "Just balance the text out nicely. the end!"

1. Each paragraph is measured as drawn: its text without Markdown marks, in its face, in the room its quote bar or list
   gutter leaves. A bubble holding an image, a table or a code block, a paragraph wrapping to fewer than two lines at
   the cap, or a word wider than the cap, keeps the cap (`person_bubble_max_percent` less padding).
2. Widths from the cap downward are tried: each next width is
   `const:src/view.cpp:3265:balance-step-px` under the last wrap's widest line, down to
   `const:src/view.cpp:3243:balance-narrowest`, at most `const:src/view.cpp:3246:balance-most-tries` widths.
3. Each wrap is costed over every line of every paragraph that wraps: (room left in the line ÷ widest line)², the
   paragraph's last line weighted `const:src/view.cpp:3259:balance-last-line-weight`. The cheapest wins; ties keep the
   wider.
4. A paragraph of more than four lines at the cap (`const:src/view.cpp:3204:balance-long-run-lines`) costs only its
   last line, and only for room beyond `const:src/view.cpp:3258:balance-long-run-tail-allowance` of the width; its
   widths step by at least `const:src/view.cpp:3245:balance-long-run-stride`.
5. The bubble's max width becomes the chosen wrap's widest line plus `const:src/view.cpp:3270:balance-spare-px`, never
   past the width it was broken at, plus the side padding. Nothing changes when the result is within half a pixel of
   the cap.

## 3.6 Data cards (T9)

The window recognises four kinds of answer by their text (view.cpp:62-71, 4444-4450, 4525-4567). Each is drawn inside
the entry's bubble; for usage answers the entry's box takes `ui_style.bubble_padding_y` / `bubble_padding_x` padding
and the Bubble fill, so an AI reply that is a usage answer gets a fill it otherwise lacks (view.cpp:4450-4458). Its
blocks stand `ui_style.bubble_padding_y` apart.

### /usage cost report

- Trigger: an AI or notice text whose first non-blank text starts "Total cost:" and that holds
  "Total duration (API):" (older harness output), or an AI reply that directly follows the person's `/usage` (tool lines
  between are skipped).
- Layout for the cost report (view.cpp:74-120): a heading `const:src/view.cpp:76:usage-cost-heading` (Heading role).
  Each "name: value" line becomes a block: the name in Strong, `const:src/view.cpp:111:usage-cost-name-gap`, the value
  in Body. Names are relabelled `usage-relabel-api`, `usage-relabel-wall`, `usage-relabel-changes`. After the line
  "Usage by model:" a block `const:src/view.cpp:85:usage-cost-models` (Strong), then each model as its own block: the
  name Strong, its price moved after the name behind `const:src/view.cpp:107:usage-price-separator`, a line feed, the
  rest in BodySmall. "Prompt cache" lines are laid out like model lines.

### /usage subscription grid

- Trigger: a notice starting "**Usage**" and a line feed whose every other line is "<name> <balance>" ending in "% left"
  or " unavailable" (view.cpp:4525-4547). Any other line: drawn as plain Markdown instead.
- Layout (view.cpp:4549-4559): `const:src/view.cpp:4550:usage-grid-title` in Strong; then two columns,
  `transcript_style.caption_padding_x` apart: names left-aligned, balances right-aligned, both Body. Footer
  `const:src/view.cpp:4530:usage-grid-footer` (without its line feed) when the text ends with it, or when it ends with
  `usage-grid-legacy-footer` and some balance is "0% left".
- A notice starting "**Subscription usage**" gets the usage box and is drawn as Markdown.

### /info card

- Trigger: a notice starting "**Session info**" that parses as sections: a line "**Title**" opens a section; "- **Label:**
  value" is a labelled row; any other line or "- value" an unlabelled row; the first section must be "Session info" with
  at least one row (chat_markdown.cpp:322-351). Otherwise plain Markdown.
- Layout (view.cpp:4349-4440; Glenn, 2026-12-03: "The /info page feels poorly laid out"): each section's title in the
  Strong role in `notice_ink`, sections one `ui_style.line_pitch` apart, rows starting
  `heading_gap_lines` line pitches under the title. A labelled section is a borderless two-column table: labels in Body,
  `notice_ink` faded to `ui_style.prompt_markup_opacity`, one body em right of them the values; rows
  `list_item_gap_lines` line pitches apart. A section of values alone is a column of them. Values are inline Markdown:
  code in the monospace face with no chip, links in the link ink. The card is as wide as its content.

## 3.7 Visibility (B2)

### What is always left out

- A tool line whose text starts with any `transcript_style.hidden_tool_prefixes` entry, and every tool line when
  `transcript_style.show_tools` is off (view.cpp:3881-3883).
- A notice containing any `transcript_style.hidden_notice_fragments` entry, and every notice when
  `transcript_style.show_notices` is off (window_app.h:225-230). Limits: at most 32 strings of 1 to 256 bytes each.
- Never a switch notice (view.cpp:3880).
- A failure of an AI's session is never an entry (AGENTS.md AI tabs; Glenn, 2026-11-29: "Hide these. they don't really
  add value to me. they are just noise.").

### Hide mode

- Toggle: the hide-mode keys (`window.star:_HIDE_MODE_KEYS`, keys part) and the phone menu's row; one setting for every
  AI tab (view.cpp:2299-2330).
- Default when nothing is saved, or the saved file cannot be read: on (`const:src/tab_order.cpp:645:hide-mode-default`).
  Kept across launches in `hide-mode.txt` in the window's home: `hide-mode-file-header`, then "hide" or "show"
  (tab_order.cpp:616-663).
- Hidden in hide mode (window_app.h:233-251, view.h:296-298): entries whose kind is in `transcript_style.hide_mode.kinds`
  (any of "tool", "bus", "notice"; "ai" and "person" are refused), and notices containing any
  `transcript_style.hide_mode.notice_fragments` entry.
- Kept in hide mode, whatever `kinds` says: the AI's text, the person's messages, any entry the server marked `answer`
  (answers to the person's commands and acts), compaction entries, switch notices. The out-of-credits bubble, the
  "Compacting…" bubble, the problem line, the sign-in caption and the cut line are not entries and show in both modes.
- Peer talk (`transcript_style.hide_mode.peer_talk` "fold"): every entry the server marked `peer` shows nothing: no line,
  no count, no gap (view.cpp:2463-2478). The exception is the AI's text that ends a peer turn with a question (its last
  non-blank line ends with "?" or a full-width question mark, sync/attention.h:50-52), which shows as the AI's text once
  the turn is over; until that is known, nothing after it is laid out. Growing peer text never draws
  (view.cpp:5356-5363). "show" draws peer talk as any entry.
- Runs collapse: a run of switch bubbles, or of compaction bubbles, with nothing shown between, is one bubble, the
  latest (both modes; section 3.3).
- Hidden joins replies: in hide mode an AI text that follows an AI text with only hidden entries between stands as a
  continuation, its top taken back by (`ui_style.entry_gap` − `ui_style.line_pitch`) so the two read as one reply with
  a paragraph's gap (view.cpp:381-386, 2491-2497). The growing reply does the same (view.cpp:5354-5362).
- On toggle the view stays on the entry at its top, as far into it as it was; if that entry is now hidden, on the first
  shown entry after it; with none, at the end (view.cpp:2299-2330, 5242-5270). The change draws without a flicker; the
  find count is recounted.
- Owner rules (AGENTS.md AI tabs): Glenn, 2026-11-30: "Make hide the default.", "OK so hide mode does not apply to
  informational responses", "It's meant to hide AI to AI talk and chatter" and "and AI command line stuffs"; Glenn,
  2026-12-02: "i don't need or want to see 3 messages with stella".

### Notices clearing

The problem line (`view.problem`) and the session's sign-in caption end on the person's next key press in an AI tab: any
key down that is not a modifier alone, before the key is handled, so a notice the key itself writes still shows
(frame_host.cpp:2710-2720). Code comment: "Glenn, 2026-12-01: notices never stick". A key press that produces new
notices replaces the line with them (view.cpp:5933-5940).

### Whole-window lone lines

One short line centred across and down the whole window, not the area under the strip, in a layer with no dim
(view.cpp:8354-8379; code comment, owner 2026-11-29: "IT IS NOT VERTICALLY CENTERED"). Except `connecting`, each line is
a caption bubble (fill `transcript_style.fill`, caption padding) holding Body text centred.

| Line | When | Words | Tone |
|---|---|---|---|
| `connecting` | the sprint tab has no page and the window is still connecting | `ui_text.connecting_label`, Title role at `ui_style.connecting_text_size`, line height `ui_style.display_line_height`, in `ui_colors.connecting_ink` pulsing with the prompt's caret (motion part), no bubble (view.cpp:2401-2403, 6002-6021) | notice |
| `dashboard_failed` | the sprint tab has no page | `ui_text.dashboard_failed` if the load failed, else `ui_text.dashboard_unavailable` (view.cpp:2397-2406) | notice |
| `dashboard_status` | under `dashboard_failed` while the link has a status line: centred at `lone-line-second-offset`, `lone-line-second-height` tall, BodySmall | the link's status | status |
| `terminal_problem` | a terminal tab whose shell cannot run here (Windows without WSL2) | the terminal's problem (view.cpp:2362-2368) | notice |
| `no_tabs` | the window has no tabs and no refusal card shows | `view.notice` (view.cpp:5179-5185) | status |

AGENTS.md AI tabs (Glenn, 2026-11-29, of the dashboard error): "that's a nasty error message there (long and farty)":
the failed load is one short centred line; its address, cause and retry go to the log.

### Find in the transcript: matching

The find bar (its look and keys: find bar part) opens only on AI tabs (view.cpp:4079-4090). What it matches:
- Units searched per entry (view.cpp:3896-3925): nothing for an entry left out in the current mode (`hiddenEntry`); for
  a bus message, its `ui_text.bus_label` line and its body; for a tool line, or with Markdown off, the entry's raw text;
  otherwise each parsed paragraph's list marker, table cells' runs and runs, without the quote bar.
- Matching (transcript_find.cpp:9, 25-39): byte comparison, case folded for ASCII A to Z only; matches do not overlap;
  an empty query matches nothing. The query is cut at `const:src/transcript_find.h:40:kMaxQueryBytes` on a character
  boundary. Counting stops at `const:src/transcript_find.h:41:kMaxMatches` and the count is then "at least".
- Starting point: a new query's cursor is the newest match, the last in the transcript (transcript_find.cpp:140-142).
- Next goes to the newer match and wraps from the newest to the oldest; previous goes older and wraps from the oldest
  to the newest (transcript_find.cpp:157-167).
- When the transcript changes, the cursor stays on its match (by server origin and ordinal); if that match is gone, on
  the next later match, else the newest (transcript_find.cpp:143-154).
- Counting is spread over frames, `const:src/view.h:288:kFindUnitBytes` of entries per frame, newest first; the count
  grows as older entries are read (view.cpp:4064-4076). Hide mode toggled recounts.
- Showing: matches in the items laid out are lit `ui_colors.find_match`, the current one `ui_colors.find_current`
  (view.cpp:3969-4013). When the current match's item is out of view, the view scrolls so the item's top sits
  `const:src/view.cpp:5318:find-reveal-fraction` down, then reveals its line at once (view.cpp:5292-5322, 4009-4012).

## 3.8 Platforms

- macOS, Linux, Windows: as above. `terminal_problem` arises on Windows without WSL2.
- iOS and Android: with `ui_flags.mobile_full_width_replies` on (shipped), `transcript_style.reply_width` and
  `ui_style.person_bubble_max_percent` both become 100 (view.cpp:9135-9149, main_ios.cpp:452, main_android.cpp:629), so
  replies and person bubbles take the column's whole width; balancing still applies within it. Tables in AI replies
  stretch edge to edge (section 3.4).
- Any platform: reduced motion (OS setting) stops glyph birth, the sent flash, the held bubble's marching and pulse;
  glyph birth and the sent flash also need an HDR display (headroom above 1).

## 3.9 Disagreements

- `transcript_style.ink`: "#ffffff" (config.json) vs 0xf3f3f3 (src/window_app.h:191, stale C++ default).
- `transcript_style.person_ink`: "#ffffff" (config.json) vs "same as ink" = 0xf3f3f3 (src/window_app.h:192,
  window_app.cpp:700-701).
- `transcript_style.glyph_seconds`: 0.133333 (config.json) vs 0.4f (src/window_app.h:263).
- `transcript_style.glyph_stagger`: 0.018333 (config.json) vs 0.055f (src/window_app.h:263).
- `transcript_style.person_flash_seconds`: 0.15 (config.json) vs 0.45f (src/window_app.h:264).
- `transcript_style.panel_fill`: "#15171b" (config.json) vs unset, falling back to `tab_style.fill` (src/window_app.h:195).
- `transcript_style.command_ink`: "#86c5ff" (config.json) vs unset (src/window_app.h:195).
- `transcript_style.hidden_notice_fragments`: six strings (config.json) vs empty (src/window_app.h:224).
- `transcript_style.tool_inks`, `tool_previews`, `tool_prompts`: maps (config.json) vs empty (src/window_app.h:260-261).
- AI replies have no bubble: Part::AssistantMessage has no fill (view.cpp:356-362) vs AGENTS.md Display: "The person’s
  messages and the AI’s replies use dark bubbles."
- Switch bubble words: code shows "Switched to <email>" in bold `ui_colors.switch_ink`, the label dropped, the email not
  accented (view.cpp:4986-4989, model.h:50-58) vs AGENTS.md Accounts: "adds a transcript notice, “Switched to <email>
  (<short name>)”, with the email accented". `transcript_style.switch_email_ink` is read only by `switchLabel`, whose
  accent branch no entry reaches (a notice that would reach it is a switch line and takes the switch bubble).
- Out-of-credits first line: code `ui_text.credits_out` then the account on its own line (view.cpp:5404-5410) vs
  AGENTS.md AI tabs rule "The "Out of credits" bubble names the account": "its first line is "Out of credits on
  <account>" in bold white". The later rule in AGENTS.md ("Out of credits is a status display") agrees with the code.
- Find counts folded peer talk: in hide mode the find bar searches the AI text of peer turns (findUnits checks
  `hiddenEntry`, which does not fold peer talk; view.cpp:3896-3899), so matches are counted in entries the transcript
  does not show, vs AGENTS.md AI tabs (Peer talk): "in hide mode it is no transcript item at all".
- Find units for tool lines are the raw entry text (view.cpp:3906-3909), while the line drawn is the compact label
  (`tool_previews` / `tool_prompts`); a match in the hidden part of the raw text is counted but has nothing to light.
- docs/ui-configuration.md:93 `transcript_style.panel_fill: "#272728"` vs config.json "#15171b".
- docs/ui-configuration.md:100 "File tools use `#aa79dd`" vs config.json `tool_inks` "#86c5ff".
- docs/ui-configuration.md:103 "Work bubbles have a noninteractive top-left chevron" vs config.json
  `transcript_style.tool_chevron` false.
- The non-AI image text `const:src/view.cpp:4665:non-AI-image-text` repeats the format of `ui_text.image_named` in C++
  instead of reading it (same words today).
