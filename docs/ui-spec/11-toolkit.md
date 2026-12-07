# 11. The toolkit: what the window relies on

The window is built on a toolkit (Prax). The other parts describe what nexus draws and decides. This part describes
everything the window takes from the toolkit without saying so: text editing, focus, the look of its controls, menus
and the modal layer, scrolling, drawing, the palette and type it starts from, and what each platform reports. An implementer
who rebuilds the window on another toolkit builds the behaviour written here.

Values written "(fixed, toolkit)" are the toolkit's own and no nexus setting reaches them. Values nexus can change name
their key with "configurable: <key>". Sizes are in points at scale 1 (the toolkit's pixels before the display's ratio).
The toolkit does not scale its own control measures with the window's `ui_style` scale steps; nexus scales only what
it sets itself. The build target is the toolkit v1.0.35 links (77764d7c).

Sources for each section are in the appendix "Sources" (11-sources).

## 11.1 Text editing: keys

The prompt is a multi-line text area. The find bar, the ask card's and the server dialog's fields and the sign-in
fields are one-line text fields.
Both edit the same way. One key map serves every platform; what differs per platform is what the window rewrites
before the toolkit sees a key (mac mode, part 10).

The toolkit names four modifiers: Shift, Control, Alt and Super. On a Mac, Option is Alt and Command is Super. On a PC,
Alt is Alt and the Windows key is Super. Caps Lock never changes a key's meaning.

- **Left, Right**: one character (a grapheme cluster). With a selection, Left and Right collapse it to its start or
  end.
- **Alt or Control with Left, Right**: one word back or forward.
- **Super with Left, Right**: start or end of the visual line.
- **Up, Down** (text area only): the previous or next visual line, keeping the caret's x. A one-line field ignores
  them, except that a field with a history recalls it.
- **Alt or Control with Up, Down**: the same as plain Up and Down.
- **Super with Up, Down**: start or end of the whole text.
- **Home, End**: start or end of the visual line. **Super or Control with Home, End**: start or end of the text.
- **Shift with any of the above** extends the selection from its anchor.
- **Backspace** removes the last code point of the cluster before the caret, so a combining mark or vowel sign can be
  corrected alone. Emoji, flags, keycaps and variation sequences go whole. **Delete** removes to the end of the next
  cluster.
- **Alt or Control with Backspace, Delete**: a word before or after. A password field deletes to the end of the text
  instead.
- **Super with Backspace, Delete**: the same as plain Backspace and Delete. The toolkit has no delete-to-line-start.
  nexus binds Command-Backspace itself (it clears the draft, part 10).
- **Super or Control with A, C, X, V**: select all, copy, cut, paste. So on a Mac, Control-A selects all and
  Control-V pastes, as Command does.
- **Super or Control with Z, Shift-Z**: the toolkit names them undo and redo but does nothing with them. **The text
  area and fields have no undo.** A rebuild need not add one; adding one is a change to vanilla.
- **Page Up, Page Down**: no edit. The key scrolls the nearest scrollable area by a page and the caret stays (11.7).
  nexus binds them to the transcript in an AI tab (part 10).
- **Enter and Shift-Enter in the text area** insert a line feed. The toolkit reports no "submit". nexus captures its
  `ui_keys` (submit, queue, force send) before the area sees them, so only unbound Enter chords reach it.
- **Enter in a one-line field** is not an edit. It activates the field (11.3); nexus binds Enter in the find bar.
- **Escape** is not an edit in either. nexus binds it.
- **No Emacs keys on a Mac.** Control-E, K, F, B, N and P do nothing. Control-A is select all, not line start.
- Printable keys, alone or with Shift, type.

**Words.** A word is a Unicode word segment that starts with a letter, a digit or connector punctuation such as `_`.
Word-forward skips what is not a word, then the word. Word-back goes to the start of the previous word and crosses
line feeds. A run of Han or Hiragana counts as one word.

## 11.2 Text editing: pointer, composition, clipboard

**Pointer.** Only the primary button edits.

- One click places the caret at the nearest character boundary.
- Two clicks select the word segment under the pointer, within its line. Because it is the segment, a double click on
  spaces or punctuation selects that run.
- Three clicks select the paragraph (between line feeds), not the visual line. In a one-line field three clicks
  select all.
- Four or more clicks select all. A password field selects all on any multi-click.
- Dragging after a multi-click extends by whole words or paragraphs.
- Shift-click extends from the anchor by character.
- There is no auto-scroll timer. While the pointer moves during a drag, the caret is scrolled into view at once; a
  still pointer past the edge does not keep scrolling.
- A multi-click counts only on the node where it started.
- What counts as a double click is the system's: on macOS and iOS the system's click count; on Windows the system's
  double-click time and half its double-click rectangle; on Linux 0.4 s and 5 points (fixed, toolkit); on Android
  0.4 s, 5 points for a mouse and 16 for a finger (fixed, toolkit).

**Input method composition.** Marked (uncommitted) text is inserted into the text as ordinary text. The toolkit draws
no underline or highlight under it. While composing:

- every key belongs to the composition. No binding and no focus move sees it, and the field ignores it as an edit;
- the placeholder hides;
- on commit, the marked text is removed and the committed text inserted;
- if the focus leaves, the marked text is removed.

nexus asks whether the prompt is composing so that Enter and Escape belong to the input method (part 10).

**Clipboard.**

- Copy and cut write plain text only. Nothing is written for an empty selection or a password field.
- Paste reads the clipboard's text, later, and inserts it. An empty paste (an image-only clipboard) does nothing.
  There is no rich text.
- Pasted line endings become line feeds. A one-line field drops them; it does not turn them into spaces. Tabs are
  kept only in the text area. Other control characters are dropped. Typed text never carries line feeds.
- nexus captures the prompt's paste key itself, to cut the text to the room left and to make attachments (part 05),
  and captures copy and cut when the selection holds a quote.

## 11.3 Key routing and focus

**Routing order.** A key press goes, in this order, to:

1. the outermost **capture** among the focused node and its ancestors;
2. else the nearest **claim** among them;
3. else **Tab or Shift-Tab** (with no other modifier) moves the focus;
4. else **Enter or Space** (with no modifier) activates the focused control, if it is pressable;
5. else the key scrolls (11.7) and still reaches the focus.

Claims made in one frame route keys in the next. nexus captures every window shortcut on the window's outermost node,
so a bound chord (Command-K, a bound Command-arrow) reaches nexus before the text area. The text area claims the
editing keys of 11.1 (arrows, Home, End, Backspace, Delete with no modifier, Alt, Control or Super; Up and Down; Enter
and Shift-Enter; A, C, X, V with Super or Control; every printable key alone and with Shift). It does not claim Z, Y,
K or other Command chords, nor Page Up and Page Down.

On a Mac the system's application menu (11.12) sees Command chords before the window.

**What takes focus.** Buttons, tabs, menu items, text fields and text areas. A tab's close glyph does not.

**Tab order** is the order the window's tree was built in (pre-order), not the visual order. Tab wraps within the
innermost focus scope: an open menu or modal is a scope, otherwise the whole window.

**The prompt takes the focus back.** On a desktop or tablet, while the prompt shows and no picker, modal or find bar
holds the focus, nexus gives the focus to the prompt every frame (part 05). So Tab from the prompt has no lasting
effect: the focus returns to the prompt by the next frame. In an AI tab a button such as "show details" therefore has
no keyboard path, by the owner's choice (R210, R211; 10.10). On the phone layout (`focus_prompt` off) Tab does move through the list's
rows and the back chevron, and Enter or Space activates them, unless a window binding captures the same chord.

**Focus ring.** Shown only after a key press (not a modifier alone); any pointer press hides it. It is a 1-point solid
outline in the palette's `accent`, 1 point outside the control, its corners the pill's, `tab_style.selected_radius` ×
k plus its offset (R020, as part 03). A text field or area also
turns its own border to `accent` while focused.

**Activation.** A pointer activates a control on release, while still inside the control it was pressed on. Enter or
Space activates the focused control on the press.

## 11.4 Buttons

nexus uses three variants. Their fills come from the palette (11.10). Every corner is `message_card.selected_radius`
(R020, R112), its fills alike; there is no shadow (fixed, toolkit).

| Variant | Fill at rest / hover / press | Border | Text | Icon |
|---|---|---|---|---|
| Default | `bg3` / `bg4` / `bg2` | `line2` | `text1` | `text2` |
| Primary | `accent` / `accentHover` / `accentPress` | `accent` | `accentText` | `textInverse` |
| Ghost | clear / `bg3` / `bg4` | clear | `text2` | `text2` |

(fixed, toolkit; the slots are configurable: `ui_palette.<slot>`)

- **Disabled**: fill `bg2` in every state, border `line1`, text and icon `text4`; a disabled Ghost stays clear with
  `text4`. No hover, no press, no hand cursor.
- **Toggled (selected)**: fill `accentWeak`, no border, text and icon `accent`.
- **Hover** fades in over 0.06 s and out over 0.12 s; **press** fades over 0.05 s (fixed, toolkit). Fading from clear
  to a fill does not darken on the way.
- An enabled button shows the hand cursor.
- **Sizes** (height; horizontal padding): small 22 and 8, medium 26 and 10, large 30 and 12 (fixed, toolkit). An
  icon-only button is square with no padding. The border is 1 point. Icon and label sit centred with a gap of 6.
- **Label**: the body-small role for small buttons, body for medium and large; never wraps. A long label overflows
  the button; it is not clipped.
- **Icons**: 12 points in a small button, 14 in medium, 16 in large (fixed, toolkit). Drawn on a 24-unit grid with a
  stroke of 2 units, round joins and caps; an icon takes the variant's icon colour.

Where nexus uses them: Ghost large for the phone list's rows, the back chevron and the strip's "+"; Ghost small for the
account control and phone "Open `<AI>`"; Ghost medium for the prompt's microphone; Primary large for the phone voice
microphone (`Talk` / `Done` / `Allow…`) and Primary for the sign-in card (not vanilla); Default medium for "show
details"; Default large for the remote terminal's key caps. Build this (R229): no modal draws a button; a selection
dialog's rows are its own lit and unlit rows (7.11) (in v1.0.35, `limitPanel` and the 3 remaining `dialogCard`
modals still use toolkit buttons/rows until migrated).

## 11.5 Menus, popovers, modals and dialogs

**Modal.** A modal covers the whole window, the tab strip included, with a cover that takes every pointer event. The
toolkit's cover is black at 55% (fixed, toolkit); nexus re-dims it (part 07). The content is centred, or, when placed
at the top (iPad, part 07), centred across at the dialog inset from the top. The content is a focus scope.

- **Opening** moves the focus to the first focusable control inside, in tree order.
- **Escape** closes it.
- **A primary press outside the content closes it.** The press lands on the cover, which is outside both the modal's content
  and the window node nexus opened it from.
- Tab and Shift-Tab cycle inside it and never leave.
- It has no scrolling and no maximum height. A taller card runs past the window's edge; nexus caps and scrolls its
  own cards where they need it (7.11).
- It plays no sound. Every sound around a modal is nexus's own (part 09).

**Dialog.** Build this (R229): the toolkit's dialog (`prKitDialog`: a header with a title and close button over a body
column) and its embedded `prKitMenu`/`prKitTextField` are never drawn—every list modal is nexus's selection dialog
(7.11) and every question or field is nexus's rounded modal (7.10), drawn in the modal layer above, with a guard test
refusing any toolkit dialog in the window. In v1.0.35, `Load` (`#1045`) and `/account` (`account_modal`) are already
migrated off `prKitDialog`, whereas `secretDialog` (Vault), `accountDialog` (Accounts list) and `serverDialog`
(Server) still call `dialogCard` (`prKitDialog`), and no guard test exists in `tests/` yet. What
nexus still takes from the toolkit for its modals is the layer above: the cover, the centring or top placement, the
focus scope, Escape and the press outside (which the selection dialog swallows, 7.3). The toolkit modal's lack of
scrolling does not reach the selection dialog, which scrolls its own rows (7.11).

**Popover** (the account menu under its control). Placed below the control's bottom-left, flipped above if it does not
fit, slid to stay on screen. Fill `bg2`, a 1-point `line3` border, corners `message_card.radius` (R020), no shadow,
no padding, no scrolling. Escape
on it or on its control closes it and returns the focus to the control; a primary press outside both closes it. While
it shows it holds the wheel. Up and Down move between its items only if the menu keeps focus (note: in v1.0.35 `accountRows` sets `.leavesFocus = true`
and calls `prUiSetFocus` on preview changes at `view.cpp:1973, 1993`; Build this: move no native focus).

**The /account card's rows** are Ghost buttons. nexus focuses the lit row every frame, so Enter or Space (no modifier)
activates the lit row through the toolkit; the arrows are nexus's own keys.

## 11.6 Tabs and the strip

- The strip is a row with a 1-point `line2` rule below and fill `bg1`. Its minimum height is the control height plus
  4. nexus uses the large size and sets the strip's height and each tab's width, height and margins itself (part 03).
- A tab has padding 13 across, a 2-point bottom border and the body face (fixed, toolkit). nexus removes the bottom
  border and styles the active tab itself.
- Unchosen tab: clear at rest, `bg2` on hover, `bg3` pressed, each fill the pill's shape, `tab_style.selected_radius`
  × k on every corner (R020, as part 03); text `text3`. Chosen tab: no
  fill, text `text1`.
- A focused tab draws the focus ring (11.3). With a tab focused, Left and Right select and focus the neighbouring tab.
- **Overflow.** The strip neither scrolls nor clips, and tabs never shrink below their width. Tabs that do not fit
  run past the window's right edge and are cut by it. With no notch this is what shows.
- **Reordering by drag** (when `reorder_tabs` is on): a press arms a drag that starts after 4 points of movement
  (fixed, toolkit); a release before that is a click. A 2-point `accent` bar marks the drop place, before the first
  tab whose middle is past the pointer. A drop reorders and selects the moved tab. Escape cancels a drag. A finger is
  the same as the mouse (no long press), and while a tab drag is armed the finger does not pan.
- The toolkit puts no limit on a tab's title length. nexus cuts titles itself (part 03).

## 11.7 Scrolling

**Wheel and trackpad.**

- A wheel "line" is 40 points on every platform (fixed, toolkit). How many lines one notch gives is the system's:
  macOS's own line delta (with its acceleration); on Windows the system's wheel-scroll-lines setting (3 by default, so
  120 points a notch); on Wayland the notch count (the toolkit also supports X11 one line per click, though nexus on Linux is Wayland-only); on Android the axis value.
- A trackpad, a precise mouse or a Wayland touchpad scrolls by points, at once.
- A wheel in lines scrolls smoothly: duration √(distance in points) × 1000/60 ms, at most 1.5 s, eased with CSS
  `ease` (cubic-bezier 0.25, 0.1, 0.25, 1) (fixed, toolkit). Quick notches add to the running scroll's target. With
  Reduce Motion on, wheel lines move at once.
- **No rubber band.** Every scroll stops at the ends. Momentum is the system's only: macOS's momentum phases pass
  through; other platforms have none, and the toolkit adds no inertia.
- A continuing wheel gesture stays on the area it started in; only a new gesture passes on to an outer area.
- nexus moves the Dashboard's page with its own glide, with its own rubber band (part 08).

**Keys.** The nearest scrollable area under the focus (or the pointer) takes: Up and Down one line (40 points); Page Up
and Page Down a page (the visible height less 40, or 40 if the area is 80 or less); Home and End the whole way.
Key scrolls are smooth unless Reduce Motion is on.

**Touch (iOS).** A finger pans through a hidden system scroll view that does not bounce, with the system's normal
deceleration (about 0.998 per millisecond). Phases: began and changed while dragging, ended on lift, momentum while
decelerating. The toolkit stops at the ends; nexus adds its own rubber band and coast (part 08). On Android a finger
does not pan through the toolkit; only a mouse wheel scrolls.

**Scrollbars.** On macOS with overlay scrollbars, and always on iOS, they float over the content and show only while
scrolling: a 6-point capsule thumb, 8 on hover, in a 12-point band; they linger 1 s then fade over 0.3 s (fixed,
toolkit). Elsewhere they take room: a 15-point track with a thumb about 8 points thick, inset 2. On Windows with
"automatically hide scroll bars" they keep their room but hide when idle.

## 11.8 The Dashboard's page

The Dashboard is an HTML page in the toolkit's page view. nexus passes the page its keys.

- **Tab and Shift-Tab** move through the page's links, buttons, form controls and anything with a tab index. Off the
  end, the focus leaves the page.
- **Enter** on a focused link or button follows or clicks it. **Space** on a focused button presses it; release
  activates.
- **Focus ring**: the page's `:focus-visible` outline, solid, 3 points wide by default, in the element's text colour,
  following its rounded corners.
- **Scroll keys**: Up and Down 40 points; Command or Control with Up or Down to the end (`board.cpp:1179-1187` `forPrax`
  rewrites Windows/Linux `Alt+ArrowUp/Down` to `Home`/`End`, blocked in v1.0.35 until 10.3 scopes `step_session` to AI
  tabs); Left and Right 40 points; Page Up and Page Down a page (as 11.7); Space and Shift-Space a page down and up;
  Home and End to the ends; any key with Alt does nothing. These are smooth, and do not follow Reduce Motion.
  nexus's glide then carries them (part 08).

## 11.9 Drawing

- **Text highlights** (the transcript's selection, the prompt's selection, find matches, code highlights) are filled
  as one rectangle per line piece, every corner `message_card.selected_radius` (R020), no joining across lines. Text over a highlight
  takes the highlight's ink.
- **Shadows and glows**: a shadow's blur is a Gaussian with sigma = blur ÷ 2, reaching 4 sigma (fixed, toolkit).
  Shadows follow the box's rounded corners. Spread grows the shape and its corner radii; a corner smaller than the
  spread grows less, so sharp corners stay sharp. Inset shadows are supported. Shadows paint bottom one first.
- **Rounded rectangles** run clockwise on screen from the end of the top-left corner's arc along the top edge. A dash
  pattern starts there. So the held bubble's dashes, whose offset nexus decreases over time, march clockwise: right
  along the top, down the right side. Where the perimeter is not a whole number of patterns, a seam shows at that
  start point.
- **Corners of controls**: every control nexus draws is rounded (R020): buttons, fields and controls inside a card at
  `message_card.selected_radius`; modal cards and popovers at `message_card.radius`; tab fills and the focus ring at
  `tab_style.selected_radius` × k (part 03).
- **The text area's box** (the prompt): padding 4 above and below and 6 at the right; a 1-point border on the right,
  top and bottom that nexus leaves invisible; nexus removes the left padding and border and draws the prompt's own
  rounded box around it (part 05). Its height is rows × line height + 10. It scrolls up and down, never across.
- **A text field's box** (the find bar, a modal's field where nexus does not draw its own pill): the button heights of 11.4 (medium 26, large 30), padding 6 across
  and none above or below, a 1-point border, fill `bg2` (`bg1` disabled). Border: `accent` while focused, `line3` on
  hover, `line2` at rest, `line1` disabled. The value scrolls along its line to keep the caret in view.
- **Placeholder** text is `text4`.
- **The toolkit's caret** (where nexus does not draw its own, as it does in the prompt, part 05): a 1-point bar in
  `text1`; 0.5 s on, 0.5 s off, restarted by each move or edit; steady with Reduce Motion on; hidden while text is
  selected.
- **Selection fill** in a field: `textSelection`, shown only while the field has the focus.

## 11.10 Palette and type

nexus starts from the toolkit's Studio Dark theme and sets some slots from its own settings (part 03). The slots it
leaves unset keep these values in vanilla. Each can be set with `ui_palette` (a `#RRGGBB` or `#RRGGBBAA` string).

| key | value |
|---|---|
| `ui_palette.accent` | `#0082E6` |
| `ui_palette.accentWeak` | `#00396959` |
| `ui_palette.accentText` | `#F6F9FC` |
| `ui_palette.accentHover` | `#2896F5` |
| `ui_palette.accentPress` | `#0070CC` |
| `ui_palette.success` | `#33AC5A` |
| `ui_palette.warning` | `#E2A520` |
| `ui_palette.danger` | `#E24947` |
| `ui_palette.bg3` | `#222428` |
| `ui_palette.bg4` | `#2B2E32` |
| `ui_palette.bgViewport` | `#050607` |
| `ui_palette.line1` | `#27292D` |
| `ui_palette.line3` | `#5A5E65` |
| `ui_palette.hudFill` | `#00000066` |
| `ui_palette.hudBorder` | `#FFFFFF12` |

The other slots (`bg0`–`bg2`, `line2`, `text1`–`text4`, `textInverse`, `textSelection`, `axisX`–`axisW`) nexus sets
from its own colours (part 03); a `ui_palette` entry overrides those too. Which slot each control draws with is given
in 11.4 to 11.9. The modal cover's black and the scrollbar greys are not palette slots (fixed, toolkit).

**Faces.** With `ui_fonts.ui` and `ui_fonts.mono` empty (vanilla), the faces are the system's:

| Platform | UI face | Mono face |
|---|---|---|
| macOS, iOS | the system UI font (SF) | the user's fixed-pitch font (normally SF Mono or Menlo) |
| Windows | Segoe UI | Consolas |
| Linux | fontconfig's `system-ui`, else `sans-serif` | fontconfig's `monospace` |
| Android | system-ui, then sans-serif, Roboto, Noto Sans | monospace, then Droid Sans Mono, Roboto Mono, Cutive Mono |

configurable: `ui_fonts.ui`, `ui_fonts.mono` (a family name).

**Text roles.** nexus sets the size, line height and weight of every role it uses (part 03), so no toolkit size shows
in vanilla. What it keeps from the toolkit is each role's tone and wrapping (fixed, toolkit):

- the caption role (nexus's account rows) is muted (`text3`) and never wraps;
- the meta role is faint (`text4`) and never wraps;
- the two strong-mono and mono-number roles (nexus's tab titles) and mono never wrap;
- every other role wraps, breaking anywhere in a long word when it must.

So in the /account card an unselected account (caption role) stays on one line, while the selected one (strong role)
wraps. A row never runs past the card: rows are clipped inside the card's rounded shape.

## 11.11 What the display and system report

**HDR headroom** (how far above white the display can show; the scanner's peak uses it, part 06):

- macOS: the screen's current extended-range maximum.
- iOS: the screen's current extended-range headroom, at least 1. tvOS: 1.
- Windows: only when the display is in HDR mode, its peak brightness ÷ its SDR white level, at least 1; read again
  each second. In SDR, 1.
- Linux and Android: always 1. No HDR peak shows there.

**Reduce Motion:**

- macOS: the system's Reduce Motion setting.
- iOS: the system's Reduce Motion setting.
- Windows: on when "Animation effects" is off.
- Linux and Android: always off. No system setting is read.

Inside the toolkit it stops smooth wheel and key scrolling and the caret's blink (11.7, 11.9). nexus's own use of it
is in part 08.

## 11.12 Keyboard reporting

- The PC's **Alt** key is reported as Alt (flag and key), never as Meta. AltGr on Linux is reported as the Alt key.
  The key the toolkit calls Meta is the Mac's Command and the PC's Windows (Super) key. nexus treats Alt as Command on
  a PC (part 10).
- **The Mac's application menu.** The toolkit installs the standard application menu: About, Services, Hide
  (Command-H), Hide Others (Option-Command-H), Show All, Quit (Command-Q). Its key equivalents act before the window
  sees the key. nexus removes the menu's Command-H so Command-H is hide mode (part 10); Quit arrives as a quit request.
- **The overlay hotkey.** On macOS a system-wide hot key is registered by key position. On Windows the key position
  (scan code) is turned into the current layout's virtual key; if the layout has no key there, no hotkey is
  registered. A combination another program holds is refused. A held hotkey does not repeat. Linux has no global
  hotkey through the toolkit.

## 11.13 Windows and their roles

**The overlay** (vanilla) is the toolkit's overlay role: a window above every other application's, on every desktop
and over full-screen windows, with no title bar, no system shadow, left out of the window list, and not activating the
application when pressed. It takes the keyboard only when nexus focuses it.

- macOS: a borderless non-activating panel at the status-window level, on all spaces, over full-screen apps, left out
  of window cycling.
- Windows: a top-most tool window that does not activate.
- Linux (Wayland-only; nexus has no X11 backend, `src/platform_linux.cpp:1-7`): a `wlr-layer-shell` overlay surface
  where the compositor supports it (`sway`, `Hyprland`, `KDE`, `river`, `labwc`), else an undecorated full-screen
  window (`GNOME`).

**Presence.** With `overlay_accessory` on (vanilla, configurable: `ui_flags.overlay_accessory`) the application is an
accessory: on macOS it has no Dock icon and no menu bar of its own; on Windows its windows have no taskbar button and
are left out of the window switcher; on Linux Wayland it is ignored.

**Backdrop.** The overlay is transparent: what is behind it shows wherever nexus does not paint. With `overlay_blur`
on (configurable: `ui_flags.overlay_blur`, off in vanilla) it is blurred instead:

- macOS: the system's HUD material, blurred whether or not the window is active.
- Windows: Acrylic, on Windows 11 22H2 and later; where the system refuses it, the overlay is opaque.
- Linux (Wayland): no blur; a blurred overlay is opaque. A transparent overlay is transparent only under a compositor,
  otherwise opaque.

**`--windowed`** is the toolkit's normal role with the system's decoration: the system title bar showing "nexus", with
close, minimise and zoom (macOS) or minimise, maximise and close (Windows), resizable, the system's corners and shadow.
On Linux (Wayland), `libdecor` or the compositor draws the frame.

## 11.14 Terminals

- **Launch and measurement**: POSIX pre-warms a spare shell (`keepShellReady`) and measures PTY grid dimensions via an
  offscreen `PrUiFrame` on a worker thread (`terminals.cpp:216-235`); WSL2 tracks foreground processes via
  `WslForeground`/`ForegroundSeen` (`terminal_watch.h`); launch reopens up to 32 saved terminal directories, and the
  server caps remote terminals at 16 (`500 × 300`, `64 KiB` input). On iOS with a hardware keyboard, `TerminalKeys::sent_`
  deduplicates `KeyDown` bytes against trailing `Text` within 1 s (`remote_terminals.h:57-76`).
- **Scrollback**: 10,000 lines (fixed, toolkit; nexus passes the toolkit's default).
- **Keys the terminal claims** while focused: every printable key and every arrow, Home, End, Page Up, Page Down,
  Insert, Delete, Backspace, Enter, Escape, Tab and F1–F12, alone or with Shift, Control, Alt, Control-Shift,
  Alt-Shift or Control-Alt. So they reach the program, not the window, unless a window binding captures the chord.
  On a Mac, Command chords stay with the window, except copy, paste, Command-Left, -Right, -Backspace (sent as
  Control-A, -E, -U) and Command-Up, -Down (scroll to the previous or next prompt).
- **Clipboard keys**: Command-C and -V on a Mac; Control-Shift-C and -V elsewhere, plus Control-Insert and
  Shift-Insert. On Windows Control-V pastes and Control-C copies when text is selected.
- **Option on a Mac** types the layout's characters; on Windows and Linux Alt sends Escape first.
- **Shift with Page Up, Page Down, Home, End** scrolls the scrollback by a page (rows less one) or to the ends.
- **Wheel**: one wheel line is one terminal row; points are divided by the row height. A program that reads the mouse
  gets the wheel instead.
- **Opening a link**: Command-click on a Mac, Control-click elsewhere. A plain click only selects.
- **Title**: what the program set, else the program's name. The toolkit sets no length limit (it drops a title
  string longer than 32 MiB whole). nexus cuts titles itself.

## 11.15 Audio on Windows

On Windows the window's sounds play through the toolkit; on macOS, iOS, Linux and Android nexus uses its own outputs
(part 09). The Windows output:

- the system's default playback device, opened again for each burst;
- shared mode (never exclusive), event-driven, with a 20 ms buffer, at "Pro Audio" thread priority (fixed, toolkit);
- 32-bit float at the format nexus asks for, 48,000 Hz stereo; Windows converts to the device's own rate. So the
  format nexus gets back is always the one it asked for.
