# 03-b. Text roles, glyphs and style constants

Line numbers: v1.0.19 (tag `v1.0.19`, commit 8ed00239). Every value below is the shipped default of vanilla nexus. A
fork or a person's customization may change any of it.

Part B of [03-chrome-roles-glyphs-a.md](03-chrome-roles-glyphs-a.md) (part A: the window and its chrome; its Terms
section defines k, role, tone and Prax). This part covers the faces (`ui_fonts`), the text roles and which element
uses which, the type and line metrics of `ui_style`, the glyphs and icons, and the constants of `src/style.h`.

Table columns as in part A: `configurable` "yes" means a person changes it with the key in the first column; otherwise
"not yet configurable (C++)", at the place in the source column.

## Text roles

### Faces

| key | value | source | configurable |
|---|---|---|---|
| `ui_fonts.ui` | `""` | `config.json` | yes |
| `ui_fonts.mono` | `""` | `config.json` | yes |
| `const:src/main.cpp:2254:default family` | `prFontFamilyGeneric(PrFontGeneric_SystemUi)` | `src/main.cpp:2254` | not yet configurable (C++) |

- The font set's default family is the system UI family (`main.cpp:2254`; the same on iOS).
- `ui_fonts.ui`: empty keeps Prax's UI family; a name replaces it for every role but Mono (`view.cpp:8832`).
- `ui_fonts.mono`: empty keeps Prax's mono family; a name replaces it for the Mono role (`view.cpp:8833`) and for
  terminal tabs (`view.cpp:9000`).
- Fallback fonts (emoji, CJK) load on a thread of their own at launch.

### Roles

`windowTheme` (`view.cpp:8890-8916`) defines every role nexus sets. Each gets italic off, weight
`ui_style.normal_weight`, letter spacing `ui_style.letter_spacing` and its mono flag, then the overrides below. Sizes
and line heights are times k.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:8898:BodyItalic` | `ui.body_size, ui.line_pitch; italic` | `src/view.cpp:8898` | by the `ui_style` keys named |
| `const:src/view.cpp:8900:Title` | `ui.title_scale * ui.body_size, ui.title_scale * ui.line_pitch; weight ui.heading_weight` | `src/view.cpp:8900` | by the keys named |
| `const:src/view.cpp:8901:Heading` | `ui.heading_scale * ui.body_size, ui.heading_scale * ui.line_pitch; weight ui.heading_weight` | `src/view.cpp:8901` | by the keys named |
| `const:src/view.cpp:8903:Display` | `card.textSize, ui.display_line_height * card.textSize` | `src/view.cpp:8903` | by the keys named |
| `const:src/view.cpp:8904:Body` | `ui.body_size, ui.line_pitch` | `src/view.cpp:8904` | by the keys named |
| `const:src/view.cpp:8905:kSelectedTabRole (MonoStrong)` | `ui.body_size, ui.line_pitch; weight tabs.selectedWeight` | `src/view.cpp:8905` | by the keys named |
| `const:src/view.cpp:8907:kTabRole (MonoNum)` | `ui.body_size, ui.line_pitch; weight tabs.weight` | `src/view.cpp:8907` | by the keys named |
| `const:src/view.cpp:8909:kAccountRole (Caption)` | `ui.body_size, ui.line_pitch; weight card.unselectedWeight` | `src/view.cpp:8909` | by the keys named |
| `const:src/view.cpp:8911:Strong` | `ui.body_size, ui.line_pitch; weight card.emailWeight` | `src/view.cpp:8911` | by the keys named |
| `const:src/view.cpp:8913:BodySmall` | `ui.label_size, ui.small_line_height * ui.label_size` | `src/view.cpp:8913` | by the keys named |
| `const:src/view.cpp:8914:Meta` | `ui.meta_size, ui.meta_line_height * ui.meta_size` | `src/view.cpp:8914` | by the keys named |
| `const:src/view.cpp:8915:Mono` | `ui.tool_size, ui.tool_pitch; mono` | `src/view.cpp:8915` | by the keys named |

Which role each element uses is fixed in C++ (not yet configurable). At k = 1 in vanilla: Body 28 on 39.76; Title
37.8, weight 700; Heading 32.2, weight 700; BodySmall 24 on 28.8; Meta 21 on 27.3; Mono 21.84 on 28.392.

Notes:

- `card.*` are `message_card.text_size`, `unselected_weight` and `email_weight` (07 owns them). `tabs.*` are
  `tab_style.weight` and `selected_weight`.
- The slots named MonoStrong, MonoNum and Caption are reused for the tab faces and the account rows
  (`view.cpp:170-172`). Despite the names, the two tab slots are not monospaced: they use the UI family. Table header
  code cells ask for MonoStrong as "code strong" (`view.cpp:3567-3568`, `:3859-3860`) and so draw in the UI font.
- Roles nexus does not set keep Prax's Studio Dark values (Undetermined 1, this part).
- Bold outside the Strong role (prompt Markdown with `prompt_style.bold`, the help sheet) uses `ui_style.bold_weight`
  (`view.cpp:6484`, `:6730`); Strong uses `message_card.email_weight` (Disagreements 3).
- Tones (`view.cpp:896-899`): chat `AxisX`, person `AxisW`, notice `AxisY`, status `AxisZ` (part A, Canvas, theme and palette).

### Role per element

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:2078:tab title` | `active ? kSelectedTabRole : kTabRole`, Primary | `src/view.cpp:2078` | not yet configurable (C++) |
| `const:src/view.cpp:2164:group caption` | `BodySmall`, status | `src/view.cpp:2164` | not yet configurable (C++) |
| `const:src/view.cpp:2203:clock` | `Meta`, status, size `ui.clock_size` | `src/view.cpp:2203` | not yet configurable (C++) |
| `const:src/view.cpp:1886:account anchor` | `Meta`, status | `src/view.cpp:1886` | not yet configurable (C++) |
| `const:src/view.cpp:1518:selector heading` | `Display`, Inverse, centred | `src/view.cpp:1518` | not yet configurable (C++) |
| `const:src/view.cpp:1531:selector row` | selected `Strong`, else `kAccountRole`; Inverse, centred | `src/view.cpp:1531` | not yet configurable (C++) |
| `const:src/view.cpp:1586:sign-in card` | `Display`, Inverse, centred | `src/view.cpp:1586` | not yet configurable (C++) |
| `const:src/view.cpp:1730:attachment caption` | `Meta`, status | `src/view.cpp:1730` | not yet configurable (C++) |
| `const:src/view.cpp:1733:attachment problem` | `BodySmall`, Danger | `src/view.cpp:1733` | not yet configurable (C++) |
| `const:src/view.cpp:1044:phone list row` | `Title`, chat | `src/view.cpp:1044` | not yet configurable (C++) |
| `const:src/view.cpp:1086:phone voice text` | `Body` centred; small lines `BodySmall`, status | `src/view.cpp:1086` | not yet configurable (C++) |
| `const:src/view.cpp:1144:phone title` | `Heading`, chat, centred | `src/view.cpp:1144` | not yet configurable (C++) |
| `const:src/view.cpp:2374:whole-window line` | `Body`, notice, centred | `src/view.cpp:2374` | not yet configurable (C++) |
| `const:src/view.cpp:2415:dashboard status` | `BodySmall`, status, centred | `src/view.cpp:2415` | not yet configurable (C++) |
| `const:src/view.cpp:6008:connecting line` | `Title`, notice, centred; size `ui.connecting_text_size` | `src/view.cpp:6008` | not yet configurable (C++) |
| `const:src/chat_markdown.cpp:48:markdown run` | code `Mono`; h1 `Title`; h2+ `Heading`; strong `Strong`; emphasis `BodyItalic`; else `Body` | `src/chat_markdown.cpp:48` | not yet configurable (C++) |
| `const:src/view.cpp:4624:quote mark` | `Heading` | `src/view.cpp:4624` | not yet configurable (C++) |
| `const:src/view.cpp:4950:bus label` | `Meta`, chat | `src/view.cpp:4950` | not yet configurable (C++) |
| `const:src/view.cpp:4987:switch and compaction bubble` | `Strong`, chat | `src/view.cpp:4987` | not yet configurable (C++) |
| `const:src/view.cpp:5072:tool line` | `Mono`, status | `src/view.cpp:5072` | not yet configurable (C++) |
| `const:src/view.cpp:5410:credits bubble` | first line `Strong`, rest `Body` | `src/view.cpp:5410` | not yet configurable (C++) |
| `const:src/view.cpp:5632:scanner overflow role` | `Meta`, status | `src/view.cpp:5632` | not yet configurable (C++) |
| `const:src/view.cpp:4060:find count` | `BodySmall`, status | `src/view.cpp:4060` | not yet configurable (C++) |
| `const:src/view.cpp:6681:prompt faces` | `Body` (`Strong` with `prompt_style.bold`), italic `BodyItalic`, code `Mono` | `src/view.cpp:6681` | not yet configurable (C++) |
| `const:src/view.cpp:7008:ask card line` | `Display`, Inverse, centred | `src/view.cpp:7008` | not yet configurable (C++) |
| `const:src/view.cpp:7154:lock card` | `Display`, Inverse, centred | `src/view.cpp:7154` | not yet configurable (C++) |
| `const:src/view.cpp:7301:session menu row` | `kTabRole`, Primary | `src/view.cpp:7301` | not yet configurable (C++) |
| `const:src/view.cpp:7449:dialog row` | `kDialogRowRole` (`Body`) | `src/view.cpp:7449` | not yet configurable (C++) |
| `const:src/view.cpp:8176:disconnected card` | `Display`, Inverse, centred | `src/view.cpp:8176` | not yet configurable (C++) |
| `const:src/view.cpp:8794:status line` | `BodySmall`, status, centred | `src/view.cpp:8794` | not yet configurable (C++) |

## ui_style: type and line metrics

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.body_size` | `28` | `config.json` | yes |
| `ui_style.label_size` | `24` | `config.json` | yes |
| `ui_style.meta_size` | `21` | `config.json` | yes |
| `ui_style.terminal_size` | `21` | `config.json` | yes |
| `ui_style.connecting_text_size` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.tool_size` | `21.84` | `config.json` | yes |
| `ui_style.tool_pitch` | `28.392` | `config.json` | yes |
| `ui_style.line_pitch` | `39.76` | `config.json` | yes |
| `ui_style.title_scale` | `1.35` | `config.json` | yes |
| `ui_style.heading_scale` | `1.15` | `config.json` | yes |
| `ui_style.small_line_height` | `1.2` | `config.json` | yes |
| `ui_style.meta_line_height` | `1.3` | `config.json` | yes |
| `ui_style.display_line_height` | `1.42` | `config.json` | yes |
| `ui_style.normal_weight` | `400` | `config.json` | yes |
| `ui_style.heading_weight` | `700` | `config.json` | yes |
| `ui_style.bold_weight` | `700` | `config.json` | yes |
| `ui_style.letter_spacing` | `0` | `config.json` | yes |
| `ui_style.code_line_height` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.quote_line_pitch` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.list_column_em` | (value in 04-transcript.md) | `config.json` | yes |

- Every key but `terminal_size`, `connecting_text_size`, `bold_weight` and the last three drives the Roles table.
- `terminal_size`: a terminal tab's cell size, times k (`view.cpp:9001`). `bold_weight`: bold set outside the Strong
  role (Roles notes). `body_size`, `line_pitch` and `tool_pitch` are at least 1
  (`window_app.cpp:824`).
- `connecting_text_size`: the "connecting" line's size, line height `display_line_height` (`view.cpp:6006-6020`; 08
  describes the line).
- `code_line_height`, `quote_line_pitch`, `list_column_em`: line metrics of code blocks, quotes and list markers (04
  describes where).

## Glyphs and icons

Every glyph below is a literal in C++. No key chooses it unless one is named.

### Markdown glyphs

| key | value | source | configurable |
|---|---|---|---|
| `const:src/chat_markdown.cpp:45:quote marker` | `"│ "` | `src/chat_markdown.cpp:45` | not yet configurable (C++) |
| `const:src/chat_markdown.cpp:77:thematic break` | `"────"` | `src/chat_markdown.cpp:77` | not yet configurable (C++) |
| `const:src/chat_markdown.cpp:95:bullet` | `"•"` | `src/chat_markdown.cpp:95` | not yet configurable (C++) |
| `const:src/chat_markdown.cpp:95:ordered marker` | `std::to_string(list.next++) + "."` | `src/chat_markdown.cpp:95` | not yet configurable (C++) |
| `const:src/chat_markdown.cpp:98:task done` | `" ☑"` | `src/chat_markdown.cpp:98` | not yet configurable (C++) |
| `const:src/chat_markdown.cpp:98:task open` | `" ☐"` | `src/chat_markdown.cpp:98` | not yet configurable (C++) |
| `const:src/chat_markdown.cpp:152:remote image` | `" (" + destination + ")"` | `src/chat_markdown.cpp:152` | not yet configurable (C++) |
| `const:src/view.cpp:4609:literal bar stand-in` | `"┃ "` | `src/view.cpp:4609` | not yet configurable (C++) |

- Quote marker: the parser starts each quoted paragraph with it; the transcript removes it and draws the quote's bar
  instead, and copy and quote-into-prompt remove it too. A literal "│ " in the source is swapped for the stand-in for
  classification only (`view.cpp:4603-4609`); the stand-in is never drawn.
- List marker: bullet or number and ".", then a task box for a task item, then one space; the marker columns set the
  hanging indent (`chat_markdown.cpp:93-101`).
- Remote image: an image whose address is not an absolute local path shows as its alt text and " (address)"
  (`chat_markdown.cpp:138-153`). Only `http://` and `https://` links are clickable (`chat_markdown.cpp:133`).

### Quote marks

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:4695:opening quote mark` | `"“"` | `src/view.cpp:4695` | not yet configurable (`src/view.cpp:4695`); shown only by `quote_style.show_marks` |
| `const:src/view.cpp:4871:closing quote mark` | `"”"` | `src/view.cpp:4871` | not yet configurable (`src/view.cpp:4871`); shown only by `quote_style.show_marks` |

Drawn only when `quote_style.show_marks` is true (04 owns it; shipped off). When on, each is a Heading span.

### Cut marks and counts

| key | value | source | configurable |
|---|---|---|---|
| `const:src/account_menu.h:173:ellipsize default marker` | `"…"` | `src/account_menu.h:173` | not yet configurable (C++) |
| `const:src/view.cpp:5119:tool line cut mark` | `""` | `src/view.cpp:5119` | not yet configurable (C++) |
| `const:src/view.cpp:6601:goal cut` | `out + "…"` | `src/view.cpp:6601` | not yet configurable (C++) |
| `const:src/view.cpp:1204:phone title cut` | `cut + "…"` | `src/view.cpp:1204` | not yet configurable (C++) |
| `const:src/view.cpp:1099:voice tail cut` | `"…" + tail.substr(cut)` | `src/view.cpp:1099` | not yet configurable (C++) |
| `const:src/view.cpp:4054:find count capped` | `"+"` | `src/view.cpp:4054` | not yet configurable (C++) |
| `const:src/view.cpp:5632:scanner overflow` | `"+" + std::to_string(count - lamps)` | `src/view.cpp:5632` | not yet configurable (C++) |
| `const:src/view.cpp:2171:new terminal button` | `"+"` | `src/view.cpp:2171` | not yet configurable (C++) |
| `const:src/view.cpp:6984:secret mask` | `"••••••••"` | `src/view.cpp:6984` | not yet configurable (C++) |

- Ellipsis (`ellipsize`, `account_menu.h:170-190`): a menu row, dialog row, session name or field cut to fit ends in
  "…". A cut falls between whole characters. If only the ellipsis fits, the text is the ellipsis alone; if not even
  that fits, it is empty.
- Tool line: cut at the last whole character that fits, with no mark.
- Goal: the last line that fits ends with the ellipsis, trailing spaces removed (`view.cpp:6576-6611`).
- Phone title: as many characters as fit, then the ellipsis. Voice tail: the reply's last 280 bytes with a leading
  ellipsis (`view.cpp:1093-1100`).
- Find count: "+" after the total when the match list is capped (02 owns `ui_text.find_count`).
- Scanner overflow: "+N" beside the lamps (06). New terminal: "+" after the last tab (iPadOS).
- Secret mask: eight bullets in place of a stored secret (07).
- Built elsewhere: `account_menu.mark` (07), `ui_text.attachment_more` (02), the "Account · " caption and the `/usage`
  separator (02).

### Icons per control

Icons are Prax Studio icon kinds, drawn by Prax.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:1105:phone open-AI button` | `PrStudioIconKind_ChevronRight` (Ghost, Sm) | `src/view.cpp:1105` | not yet configurable (C++) |
| `const:src/view.cpp:1113:phone microphone` | `listening ? Stop : Audio` (Primary, Lg) | `src/view.cpp:1113` | not yet configurable (C++) |
| `const:src/view.cpp:1162:phone back` | `PrStudioIconKind_ChevronLeft` (Ghost, Lg, icon only) | `src/view.cpp:1162` | not yet configurable (C++) |
| `const:src/view.cpp:1692:attachment stamp` | `Script`; loading `More`; failed `Alert` | `src/view.cpp:1692` | not yet configurable (C++) |
| `const:src/view.cpp:1750:prompt microphone` | `listening ? Stop : Audio` (Ghost, Md) | `src/view.cpp:1750` | not yet configurable (C++) |
| `const:src/view.cpp:1887:account anchor chevron` | `PrStudioIconKind_ChevronDown`, `meta_size * k * account_chevron_scale` | `src/view.cpp:1887` | not yet configurable (C++) |
| `const:src/view.cpp:1916:account row preview` | `preview ? ChevronRight : None`; kit check on the current row | `src/view.cpp:1916` | not yet configurable (C++) |
| `const:src/view.cpp:5061:tool chevron` | `PrStudioIconKind_ChevronRight`, stroked path | `src/view.cpp:5061` | shown by `transcript_style.tool_chevron` (04) |
| `const:src/view.cpp:7456:dialog row` | `PrStudioIconKind_None`, kit check on the current row | `src/view.cpp:7456` | not yet configurable (C++) |

Key-cap symbols in the help sheet come from `window.star` `_help_config` (07, 10).

## src/style.h constants

State: live (read by drawing code), dup (live, repeats a key's value), dead (read by nothing but comments or other
constants of this file).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/style.h:18:kBodySize` | `28` | `src/style.h:18` | not yet configurable (C++) |
| `const:src/style.h:19:kTabSize` | `26` | `src/style.h:19` | through `tab_style.tab_height` |
| `const:src/style.h:20:kTerminalSize` | `21` | `src/style.h:20` | not yet configurable (C++) |
| `const:src/style.h:24:kU` | `kBodySize` | `src/style.h:24` | not yet configurable (C++) |
| `const:src/style.h:25:kLinePitch` | `1.42f * kU` | `src/style.h:25` | not yet configurable (C++) |
| `const:src/style.h:26:kStripHeight` | `3.1f * kU - 6` | `src/style.h:26` | through `tab_style.height` |
| `const:src/style.h:28:kBubblePadX` | `1.07f * kU` | `src/style.h:28` | not yet configurable (C++) |
| `const:src/style.h:29:kBubblePadY` | `0.75f * kU` | `src/style.h:29` | dead |
| `const:src/style.h:30:kBubbleRadius` | `0.9f * kU` | `src/style.h:30` | through `transcript_style.radius` |
| `const:src/style.h:31:kPromptHeight` | `2.9f * kU` | `src/style.h:31` | through `prompt_style` (05) |
| `const:src/style.h:32:kPromptRadius` | `0.72f * kU` | `src/style.h:32` | through `prompt_style` (05) |
| `const:src/style.h:33:kPromptPadX` | `0.8f * kU` | `src/style.h:33` | through `prompt_style` (05) |
| `const:src/style.h:34:kPromptGap` | `0.72f * kU` | `src/style.h:34` | through `prompt_style` (05) |
| `const:src/style.h:35:kPromptMaxLines` | `8` | `src/style.h:35` | through `prompt_style` (05) |
| `const:src/style.h:39:kToolSize` | `0.78f * kBodySize` | `src/style.h:39` | dead |
| `const:src/style.h:40:kToolPitch` | `1.3f * kToolSize` | `src/style.h:40` | dead |
| `const:src/style.h:41:kToolGap` | `0.3f * kU` | `src/style.h:41` | not yet configurable (C++) |
| `const:src/style.h:44:kCursorHeight` | `1.0f * kU` | `src/style.h:44` | through `prompt_style` (05, 06) |
| `const:src/style.h:45:kCursorRadius` | `0.12f * kU` | `src/style.h:45` | through `prompt_style` (05, 06) |
| `const:src/style.h:50:kTextScaleStep` | `0.1f` | `src/style.h:50` | dead |
| `const:src/style.h:51:kTextScaleMin` | `0.5f` | `src/style.h:51` | dead |
| `const:src/style.h:52:kTextScaleMax` | `2.0f` | `src/style.h:52` | dead |
| `const:src/style.h:66:kDefaultTextSteps (desktop)` | `0` | `src/style.h:66` | dead |
| `const:src/style.h:68:kDefaultTextSteps (mobile)` | `-2` | `src/style.h:68` | dead |
| `const:src/style.h:74:kPromptPercent` | `82` | `src/style.h:74` | fallback of `prompt_style.width` |
| `const:src/style.h:81:kBackground` | `rgb(0x181818)` | `src/style.h:81` | dead |
| `const:src/style.h:86:kOverlayOpacity` | `0.60f` | `src/style.h:86` | fallback of `overlay_opacity` |
| `const:src/style.h:87:kOverlayStripFill` | `1.0f` | `src/style.h:87` | dead |
| `const:src/style.h:115:kOverlayHotkey` | `{.code = PrAppKeyCode_Backquote, .modifiers = kCommand}` | `src/style.h:115` | fallback of `overlay_hotkey` (10) |

Where each is read:

- `kBodySize`: through `kU`; also caps `prompt_style.caret_height` (05).
- `kTabSize`: `TabStyle.tabHeight` fallback (`window_app.h:55`), giving the 45.5-point compact tab.
- `kTerminalSize`: the terminals' base cell size (`terminals.cpp:450`, `remote_terminals.cpp:59`), divided out again at
  `view.cpp:9001`, so the drawn size is `ui_style.terminal_size`.
- `kU`: `TabStyle.leading` (`window_app.h:55`) and other fallbacks.
- `kLinePitch`: dup of `ui_style.line_pitch`; the phone list and back bar geometry use it (`view.cpp:1016-1206`), not
  the key (Disagreements 2).
- `kStripHeight`: dup of `tab_style.height` (80.8); `TabStyle.height` fallback (`window_app.h:54`).
- `kBubblePadX`, `kToolGap`, `kBubbleRadius`, the `kPrompt*` and `kCursor*`: fallbacks of `TranscriptStyle` and
  `PromptStyle` (`window_app.h:61-66` and on), reached without policy.
- `kPromptPercent`, `kOverlayOpacity`: fallbacks that differ from the shipped values (Disagreements 1; part A Disagreements 3).
- `kOverlayHotkey`: the hotkey's fallback (10).
- `kCommand`, `kOption`, `kCommandName`, `kKeyboardPlatform` (`style.h:91-110`): Command is the key left of the space
  bar: Command on a Mac, Alt on a PC keyboard (10).
- Dead: `kBubblePadY`, `kToolSize`, `kToolPitch`, the `kTextScale*` and `kTextSteps*` set, `textScale`,
  `kDefaultTextSteps` (the live scale is `ui_style.zoom_*`, `ui_settings.h:17-20`), `kBackground` (a comment in
  `terminals.h:6` only), `kOverlayStripFill`.

## Disagreements

1. Prompt width fallback. `style::kPromptPercent` `82` at `src/style.h:74` vs `prompt_style.width` `98` at
   `config.json`.
2. Line pitch copy. `kLinePitch` (`src/style.h:25`, `1.42f * kU` = 39.76) sizes the phone list and back bar
   (`src/view.cpp:1016-1206`) in place of `ui_style.line_pitch` (`config.json`, 39.76): a changed `line_pitch` does not
   move them.
3. Bold weight copies. Strong takes `message_card.email_weight` (`src/view.cpp:8912`); other bold takes
   `ui_style.bold_weight` (`src/view.cpp:6484`, `:6730`). Both `700` in `config.json`.
4. Canvas colour copy. `style::kBackground` `0x181818` (`src/style.h:81`, read by nothing; `src/terminals.h:6` still
   names it as the terminal's background) vs `ui_colors.background` `"#0c0f13"` at `config.json`.

No element of this part has a square edge or a mouse-only action of its own: glyphs and roles are text.

## Merged, not yet live

1. #990: `style::kOverlayOpacity` 0.60f to 1.0f (part A, Merged 1).
2. #985: `kSessionTitleEm` and the session separator are removed from `src/view.cpp` (part A, Merged 2); the
   ellipsis glyph stays in use elsewhere.
3. `config.json` on main drops `ui_style.attachment_stamp_offset` (part A, Merged 4).
No other change after v1.0.19 touches a role, a glyph, an icon or a `src/style.h` constant of this part.

## Not yet configurable

1. Default font family (system UI) — `src/main.cpp:2254`
2. Which role each element uses (Role per element) — `src/view.cpp` lines in that table, `src/chat_markdown.cpp:48`
3. Tone of each element (chat, person, notice, status) — `src/view.cpp:896-899`
4. Role slots reused for tabs and account rows — `src/view.cpp:170-172`
5. Markdown glyphs: quote marker, thematic break, bullet, ordered marker, task boxes, remote image — `src/chat_markdown.cpp:45`, `:77`, `:95`, `:98`, `:152`
6. Literal bar stand-in — `src/view.cpp:4609`
7. Curly quote marks (shown only by `quote_style.show_marks`) — `src/view.cpp:4695`, `:4871`
8. Ellipsis marker — `src/account_menu.h:173`; tool line cut with no mark — `src/view.cpp:5119`; goal cut —
   `src/view.cpp:6601`; phone title cut — `src/view.cpp:1204`; voice tail cut and its 280 bytes — `src/view.cpp:1095-1099`
9. "+" marks: find count, scanner overflow, new terminal — `src/view.cpp:4054`, `:5632`, `:2171`
10. Secret mask — `src/view.cpp:6984`
11. Every icon per control — `src/view.cpp:1105`, `:1113`, `:1162`, `:1692`, `:1750`, `:1887`, `:1916`, `:7456`
12. `src/style.h` constants marked "not yet configurable" — `src/style.h:18`, `:20`, `:24`, `:25`, `:28`, `:41`
13. Command key by key position (Command on a Mac, Alt on a PC) — `src/style.h:91-110`

## Undetermined

1. Prax's Studio Dark text defaults: the family names behind empty `ui_fonts`, and the size, line height and weight of
   every role nexus does not set. Looked in: `src/view.cpp:8826-8917`, `src/main.cpp:2254`; Prax's source is not in
   the repository.
2. How Prax draws a Studio icon kind (its stroke, size per control size, colour per tone). Looked in: the icon table's
   lines; nexus passes only the kind, variant and size.
