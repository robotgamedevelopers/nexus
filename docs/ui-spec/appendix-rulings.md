# Appendix: Rulings

Every owner ruling this specification relies on, quoted once, here. The body cites a ruling by its ID, "(R012)",
and may paraphrase it; the verbatim words live only in this appendix. The owner is Glenn, who rules on how vanilla
nexus behaves.

How to read an entry:

- **Date** is the day the owner said it. "undated" marks AGENTS.md rule text that carries no date of its own.
- **Source** is where the words are written. `AGENTS.md@main:N` is line N of AGENTS.md at v1.0.35 (commit
  ac4191e3), where the owner's newest words live; `<path>@v1.0.19:N` / `<path>@main:N` identify the historical citation where first quoted; `commit <sha>` is that commit's message. "live, to Rowan", "live" and
  "relayed" are words the owner said in conversation, relayed to the spec's writers on the date given; they are
  written nowhere else in the repository and are quoted as relayed.
- **Words** are verbatim, spelling and typing slips included. Several fragments from one exchange are joined as the
  source joins them. Where an entry is AGENTS.md rule text (the owner's recorded decision, not his spoken words), its
  note says so.
- **Rule** is what the words require of vanilla nexus, in one sentence. Values belong to the parts, not here.

Newest wins: where two rulings speak to the same point, only the newest is a rule. An older ruling appears only when
the newer one refers to it, marked "Superseded by Rxxx"; it is history, never a target. A fork or a person's
customization may change anything here (R209, R018).


## The window and overlay

### R001 — The overlay is fully opaque

- Date: 2026-12-04. Source: AGENTS.md@main:88.
- Words: "100% opacity the end. go."
- Rule: The overlay's background is fully opaque (`overlay_opacity` 1), shipped and as the fallback.

### R002 — The overlay (rule text)

- Date: undated. Source: AGENTS.md@main:88.
- Words: "nexus is an overlay: a borderless panel above other apps, on every Space and beside fullscreen apps."
- Rule: nexus is a borderless panel above other apps, on every Space and beside fullscreen apps, covering the whole screen with no Dock icon.
- Note: AGENTS.md rule text in "How nexus behaves" (the owner's decisions); not his spoken words.

### R003 — Nothing shows at launch (rule text)

- Date: undated. Source: AGENTS.md@main:92.
- Words: "At launch and relaunch nothing shows: no window, no single frame, and no change of focus."
- Rule: Launch and relaunch show nothing and take no focus; only the hotkey shows nexus, except when the hotkey fails to register.
- Note: AGENTS.md rule text (the owner's decisions).

### R004 — The hotkey (rule text)

- Date: undated. Source: AGENTS.md@main:93.
- Words: "The hotkey is Command-backtick, the key left of 1, chosen by key position."
- Rule: The shipped hotkey is Command-backtick by key position; it hides a visible overlay that has the keyboard and shows it in every other case.
- Note: AGENTS.md rule text (the owner's decisions).

### R005 — The hotkey-only window is a default, not a lock

- Date: 2026-11-30. Source: live.
- Words: none verbatim; relayed in substance (see note).
- Rule: Showing the window by the hotkey alone is the owner's default for vanilla nexus, which a person or fork may change; it is not a lock.
- Note: Relayed in substance only: "the hotkey-only window is his default, not a lock". No verbatim words were given.

### R006 — The toggle zooms and fades

- Date: 2026-12-04. Source: AGENTS.md@main:94.
- Words: "Hey, you used to have a really cool sort of zoom in thing you did on toggle", "with the system hotkey. that is suspiciously not here, as well as the quick fade in.", "get it back, and lock that in. we don't lose that. disappointed."
- Rule: The hotkey's show zooms in and fades in, and its hide zooms and fades out; no fix for something else may remove or change this.

### R007 — Yielding the keyboard hides the overlay

- Date: 2026-12-02. Source: AGENTS.md@main:95.
- Words: "i would settle for just hide"
- Rule: An overlay that yields the keyboard to another app hides; this is not a setting.

### R008 — The app switcher hides the overlay

- Date: 2026-12-02. Source: AGENTS.md@main:95.
- Words: "When ctrl-tab is pressed (handled by OS), please hide nexus overlay", "cmd-tab", "it fixes a lot of issues with the focus", "same for other platforms (e.g alt-tab on windows)"
- Rule: The OS's app switcher (Command-Tab, Alt-Tab, Win-Tab, Super-Tab) hides a shown overlay at once, on every platform.

### R009 — A launcher hides the overlay

- Date: 2026-12-03. Source: AGENTS.md@main:95.
- Words: "whenever I launch quicksilver via control-space, can you please hide the nexus window." / "this will remove teh last focus weirdness"
- Rule: On macOS a listed launcher (shipped: Quicksilver) opening over the overlay hides it, the keyboard staying with the launcher.

### R010 — A dismiss gives the keyboard back

- Date: 2026-11-29. Source: AGENTS.md@main:95.
- Words: "gives it back to the app (on Windows, the window) the person was in before the show, so it takes typing with no click"
- Rule: Hiding the overlay that holds the keyboard gives it back to the app the person was in before the show.
- Note: AGENTS.md's wording of the owner's 2026-11-29 decision, not his spoken words.

### R011 — No separate unlock

- Date: 2026-11-26. Source: AGENTS.md@main:101.
- Words: "the signed-in OS session is sufficient"
- Rule: The desktop client asks for no nexus unlock; the signed-in OS session is the access control.
- Note: AGENTS.md's wording of the owner's decision.

### R012 — No attention mark on a tab

- Date: 2026-11-29. Source: AGENTS.md@main:141.
- Words: "I don't like the dot near an AIs name when they have something to say or need attention.", "I don't need it."
- Rule: No AI's tab carries a dot or any other attention mark.

### R013 — Form factor decides

- Date: 2026-12-03. Source: AGENTS.md@main:288.
- Words: "we really have different form factors here. phone vs. tablet vs. watch" and "there should be as much as possible, parity across say, android vs. apple versions of each."
- Rule: Layout follows the form factor (phone, tablet, desktop), never the operating system, with parity across platforms.

### R014 — No clock where the system shows one

- Date: 2026-12-03. Source: AGENTS.md@main:289.
- Words: "on ipad there is no reason to show the time/date, because ipad does that already and we can't cove rit.", "OK please remove the time from the android too"
- Rule: iOS, iPadOS and Android show no clock in the header; macOS, Windows and Linux keep it.

### R015 — A finger drag scrolls

- Date: 2026-12-03. Source: AGENTS.md@main:290.
- Words: "on teh ipad, finger dragging doesn't scroll the dashboard (it should)", "on finger, hold and drag should mimic the ipad safari drag", "OK for all touch screens, i think it's important to say this, the touch and drag in the output window is scroll oK?", "not select.", "double tap can select paragraph etc. that's fine -- and then quote."
- Rule: On every touch screen a finger's drag scrolls as Safari does and never selects; a double tap selects and quotes.

### R016 — Tablet edge

- Date: 2026-12-03. Source: AGENTS.md@main:291.
- Words: "check the padding on left/right below"; "it seems excessive on the ipad. wasting a lot of space on a smaller screen"
- Rule: On a tablet the first tab, the transcript and the composer share one edge, `ui_style.tablet_edge` from each side.

### R017 — Hardware keyboard first

- Date: 2026-12-03. Source: AGENTS.md@main:292.
- Words: "i'd want to actually have the real keyboard used preferentially for any tablet, or phone vs. text input, got it?"
- Rule: On a tablet or phone an attached hardware keyboard is the input; the software keyboard shows only with none attached.


## Principles

### R018 — The goal

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "The goal for nexus to be a starting point for people to customize their own UI and workflow exactly how they like it."
- Rule: Vanilla nexus is a starting point: every shipped behaviour is a default a person or fork may change.

### R019 — Keyboard first

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "Everything being keyboard navigable FIRST"
- Rule: Every action is reachable from the keyboard first; the pointer is only ever a second way.

### R020 — No square edges

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "I think this is our design language. No square edges." + "all inner and outer edges rounded as the two join"
- Rule: Every shape nexus draws has rounded corners, and where two shapes join (a menu and its tab) the inner and outer edges are rounded as one.
- Note: Said of the session menu drawn as one bubble with its tab.

### R021 — Rounded images

- Date: 2026-12-03. Source: AGENTS.md@main:283.
- Words: "I don't want the image surrounded by a bubble." / "Just make the image the bubble (no grey). rounded edges are good."
- Rule: A pasted image is its own bubble: nothing behind it, clipped to rounded corners.

### R022 — Input acts on the press

- Date: 2026-12-02. Source: AGENTS.md@main:179.
- Words: "it should immediately correspond (as with all sound effects) to the input event" / "play it *first*" / "everything driven by the user from input, must have immediate change (visuals, sounds...)"
- Rule: Every sound and visual change input drives happens on the input event, first, never on the server's round trip.
- Note: LOCKED, "Prompts and sending" rule 3.

### R023 — Effects never wait on the rules

- Date: 2026-12-02. Source: src/window_app.h@v1.0.19:122.
- Words: "every effect and sound should be triggered *immediately*"
- Rule: Plain typing runs no policy code; every effect and sound fires at once.

### R024 — Never block input

- Date: 2026-12-02. Source: AGENTS.md@main:179.
- Words: "the only thing more painful, is a blocking where inputs can't be applied. eg. like the image load."
- Rule: No input path waits on the frame thread for a decode, a file or the server.
- Note: LOCKED, "Prompts and sending" rule 3.

### R025 — A hitch is a bug

- Date: 2026-11-14. Source: AGENTS.md@main:281.
- Words: "A hitch is a bug, fixed by moving the wait off the frame thread, never by loosening the budget"
- Rule: Each frame fits its budget; anything that waits runs off the frame thread.
- Note: AGENTS.md's wording of the owner's 2026-11-14 decision.

### R026 — Never ship half a feature

- Date: 2026-12-04. Source: live.
- Words: none verbatim; relayed in substance (see note).
- Rule: A key that creates something ships with the keys that leave it and close it, never alone.
- Note: Relayed in substance only: "never ship half a feature (a key that creates ships with the keys that leave and close)". No verbatim words were given.

### R027 — Nothing typed is lost silently (rule text)

- Date: undated. Source: AGENTS.md@main:112.
- Words: "Nothing a person typed is lost silently"
- Rule: A draft or held message is never dropped without the person's act; an AI's draft is kept when the AI goes and given back when it returns.
- Note: AGENTS.md rule text, marked "(owner)".

### R028 — Fixed text is short

- Date: 2026-12-02. Source: AGENTS.md@main:465.
- Words: "Please simplify text.", "SHORT ALWAYS"
- Rule: Every fixed line is verb and object, with no articles, possessives or trailing explanation.

### R029 — AI tabs come from the server (rule text)

- Date: undated. Source: AGENTS.md@main:111.
- Words: "AI tabs come from the server's list of AIs and never close: the server is the authority, and the client holds only visual preferences and what is being typed"
- Rule: The server's list of AIs decides the AI tabs; the window holds only visual preferences and what is being typed.
- Note: AGENTS.md rule text, marked "(owner)".


## Colour

### R030 — The AI vs. human colour scheme

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "The AI vs. human color schema"
- Rule: Colour says whose a thing is: orange for the person, light blue for the AI.

### R031 — Orange is the person's

- Date: 2026-12-02. Source: AGENTS.md@main:155.
- Words: "Orange is the person's colour; this outline means "yours, not sent yet"."
- Rule: Orange marks the person's own: the held bubble's dashed outline, the caret, a modal that takes the person's input.
- Note: AGENTS.md text in the LOCKED "Prompts and sending" section.

### R032 — Grey means stopped and waiting

- Date: 2026-11-30. Source: AGENTS.md@main:206.
- Words: "It's vitally important that I can trust the grey prompt literally means 'This AI is stopped and waiting for input'"
- Rule: A solid prompt-grey cell means stopped and waiting for input, never anything else; lost or unknown state is a hollow outline.

### R033 — Broken is red

- Date: 2026-11-29. Source: AGENTS.md@main:143.
- Words: "Hide these. they don't really add value to me. they are just noise." and "if the session is broken, just make the cursor red. the end."
- Rule: A broken session is shown by a steady red cursor and is never a transcript item.

### R034 — Lost outline

- Date: 2026-11-30. Source: src/cursor.h@v1.0.19:35.
- Words: "a 1.5 pt stroke, no fill"
- Rule: The lost-server cursor is a 1.5 pt outline with no fill.

### R035 — Session lights (rule text)

- Date: 2026-12-04. Source: AGENTS.md@main:357.
- Words: "blue at work, grey stopped, red down"
- Rule: A session's light is blue while its AI works, grey when stopped, red when down.
- Note: AGENTS.md's words in the session-menu rule, not the owner's spoken words.

### R036 — Compaction is the AI's light blue

- Date: 2026-12-04. Source: AGENTS.md@main:470.
- Words: "I think the compacting should be the same light blue color with white text", "not green", "it's "the ai""
- Rule: The compaction bubble is the switch bubble's light blue with white text, the AI's colour, never green.

### R037 — Compaction as a green bubble

- Date: 2026-12-01. Source: AGENTS.md@main:470.
- Words: "Can we have compacting as a green bubble?", "bold white text", "a new color -- not used yet."
- Rule: A harness's compaction is shown as a bubble with bold white text (its colour superseded).
- Superseded by R036.

### R038 — Account switch bubble

- Date: 2026-11-30. Source: AGENTS.md@main:468.
- Words: "If you auto switch to another account, show it to me", "light blue, bold white text", "Switched to <account email>"
- Rule: Every account switch is one light-blue bubble, "Switched to <email>" in bold white, in hide mode too.

### R039 — Bus messages in blue

- Date: 2026-11-29. Source: AGENTS.md@main:143.
- Words: "I would like AI messages sent between them just to show up in full. I don't want to see the expandable summary OK?" and "You can keep them all in blue text now."
- Rule: A message from another AI shows whole, in the blue bus ink, with no fold or summary.

### R040 — Dark bubbles (rule text)

- Date: undated. Source: AGENTS.md@main:263.
- Words: "The person’s messages and the AI’s replies use dark bubbles."
- Rule: The person's messages and the AI's replies use dark bubbles.
- Note: AGENTS.md rule text.

### R041 — Sign-in card (rule text)

- Date: undated. Source: AGENTS.md@main:262.
- Words: "The selected account’s sign-in action appears in a centered opaque rounded white card in the AI tab. When an email is configured, it appears in light blue between the account title and the activation hint."
- Rule: The sign-in action is a centred opaque rounded white card, its email in light blue.
- Note: AGENTS.md rule text.


## Prompt and queue

### R042 — The prompt is the feel of the application

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "The design for the prompt entry in particular with queues and bubbles and balance is very important." "It is the feel of the application."
- Rule: The prompt, its queue, its bubbles and their balance are specified exactly; they are the application's feel.

### R043 — Prompting and sending is locked

- Date: 2026-12-02. Source: AGENTS.md@main:151.
- Words: "the design is now locked. no more changes to prompting and queing, knight rider, sounds, interrupt, nudge, and full send OK?"; "agents.md should be very clear and detailed on how the prompts and sending works, including everything we have talked about and clarified tonight."; "if these things ever change i'm going to be very angry."
- Rule: The "Prompts and sending" table and rules are LOCKED: only the owner changes them.

### R044 — The queue and the nudge are locked

- Date: 2026-12-02. Source: AGENTS.md@main:188.
- Words: "lock this in" / "don't fuck it up again"
- Rule: The queue and the nudge (the owner's nine points in AGENTS.md "Stopping") are LOCKED.

### R045 — Enter queues

- Date: 2026-12-02. Source: AGENTS.md@main:189.
- Words: "I type text and press enter. if i press enter instead of cmd-enter, it queues.", "i can repeat this and post more text then enter and queue.", "at any time i can go cmd-enter to send all. or enter (empty) to send the queued up stuff."
- Rule: Enter with text adds it to the held bubble; repeated Enters add more; an empty Enter sends what is held; Command-Enter sends all.

### R046 — Why queue and nudge

- Date: 2026-12-02. Source: AGENTS.md@main:178.
- Words: "this way you can queue and send, and let the ai hit it nicely." / "OR you can be (rarely), no it's important, fucking read it now."
- Rule: Sending never interrupts; the nudge and the full send are the only interrupts.

### R047 — The empty Enter while working is the nudge

- Date: 2026-12-02. Source: AGENTS.md@main:192.
- Words: "is supposed to be the fucking nudge (with the corresponding knight rider interrupt animation, and the actual interrupt sent to the AI)"
- Rule: While the AI works with something sent and unread, the empty Enter is the real nudge: one press, the take, the nudge sound and the scanner's flash; no send blip.

### R048 — Only unread sends can be interrupted

- Date: 2026-12-02. Source: AGENTS.md@main:199.
- Words: "I should only be able to interrupt, if there are queued up messages ready to send, and I have sent them, but the AI has not actually processed them yet."
- Rule: Nothing interrupts the AI except the empty Enter's take, and only while the server holds sent prompts the AI has not taken.

### R049 — The empty Enter goes in steps

- Date: 2026-12-02. Source: AGENTS.md@main:199.
- Words: "When I press enter, and messages are queued up in the bubble with the orange dashed outline. send them." ... "enter again, NUDGES IT"
- Rule: Working: the empty Enter first sends what is held, then (sent and unread) takes the queue with the nudge.

### R050 — Take the queue, keep the sub-agents

- Date: 2026-11-30. Source: AGENTS.md@main:202.
- Words: "If I press enter, and there is no text to send from the prompt window, i want it to mean, stop what you are doing and read any queued up prompts that you aren't reading yet."; "I'd like it not to do that, just to wake up his primary session"
- Rule: The take makes the AI read the queued prompts now, without ending its sub-agents or background work.

### R051 — Cosmetic nudge

- Date: 2026-12-02. Source: AGENTS.md@main:199.
- Words: "If there is NOTHING to interrupt the AI for. play the fucking sound and thing and make it cosmetic. but doen't interrupt the AI"; "(and cosmetic, if notihng to interrupt... ai is not working)"
- Rule: With nothing sent and unread, or the AI idle, the empty Enter is the cosmetic nudge: sound and animation, nothing sent or stopped.

### R052 — The full send

- Date: 2026-12-02. Source: AGENTS.md@main:194.
- Words: "if i have a bubble, and I go cmd-enter, that's a "full send" which is send the queue + interrupt (one step)" / "full send is only when there is one or more queued up bubbles, and then i press cmd-enter"
- Rule: With one or more held bubbles, Command-Enter sends them (and any draft, last) and interrupts, in one press.

### R053 — No silent full send

- Date: 2026-12-02. Source: AGENTS.md@main:194.
- Words: "i did a full send on a queue of 3 bubbles. no nudge. no interrupt sound.", "we had a whole conversation about the idle nudge cosmetic"
- Rule: Every full send and force full send plays the nudge sound and knight rider, cosmetic when idle.

### R054 — Command-Enter with no queue

- Date: 2026-12-02. Source: AGENTS.md@main:171.
- Words: "when i go cmd-enter, but there is no *queue*, that does not mean a "full send". it just means send normally"
- Rule: Command-Enter with text and nothing held sends normally: no full send, no interrupt, the send sound.
- Note: AGENTS.md's table writes the inner quotes unescaped.

### R055 — Command-Enter on nothing

- Date: 2026-12-03 (refined 2026-12-06, PR #1063). Source: AGENTS.md@main:199; PR #1063 (e347466c).
- Words: "cmd-enter on nothing." "--> cosmetic nudge."
- Rule: Command-Enter with an empty prompt, nothing held, and nothing queued (`queued == 0`) is the cosmetic nudge; as refined in PR #1063 (R236), when `queued > 0`, empty Command-Enter plays the nudge and sends `take_queue`, and `full_send` wakes whenever `held` or `queued > 0`.

### R056 — Force full send

- Date: 2026-12-02. Source: AGENTS.md@main:173.
- Words: "if i have no queued bubbles and i go cmd-shift-enter, that is force full send"
- Rule: Command-Shift-Enter sends the prompt (and any held bubble) and interrupts, in one press, held bubble or not.
- Note: Dated by the LOCKED section, 2026-12-02.

### R057 — Two looks for a bubble

- Date: 2026-12-02. Source: AGENTS.md@main:156; also commit b2d3f861.
- Words: "an extra state was invented for the bubble"
- Rule: A bubble has exactly two looks, held (orange dashed, marching) and sent; sent-and-unread has no look of its own.

### R058 — Show the queue

- Date: 2026-12-02. Source: AGENTS.md@main:199.
- Words: "Keep the queue, show it."
- Rule: A sent-and-unread prompt had a quieter outline of its own (superseded).
- Superseded by R057.
- Note: AGENTS.md records that the same evening's "an extra state was invented for the bubble" took this look out.

### R059 — A taken message stands below

- Date: 2026-11-30. Source: AGENTS.md@main:203.
- Words: "When I press enter to force prompt into the AI, please don't put the bubble *ABOVE* the text I forced into *(even though you do insert into)*. Put it below." and "Ignore the CLA should have been below all that."
- Rule: A message taken into the running turn stands below all the AI's text shown then; the AI's later text flows below it.

### R060 — Drafts and held bubbles are kept

- Date: 2026-12-02. Source: AGENTS.md@main:113; also live, 2026-12-02 (relay).
- Words: "We should not clear draft bubbles basically ever." and "if i have one, it should recover when you restart"
- Rule: Only the person's send or Command-Delete clears a draft or held bubble; both survive quit, crash, kill, reinstall and restart.

### R061 — Command-Delete removes attachments

- Date: 2026-12-03. Source: AGENTS.md@main:184.
- Words: "obviously if i go cmd-delete the images / files queued up are removed." and "right now cmd-delete doesn't delete the image pasted, so i have no way to cancel sending it btw."
- Rule: Command-Delete also removes every waiting attachment with the draft, on the key.

### R062 — Nothing around the prompt (rule text)

- Date: undated. Source: AGENTS.md@main:131.
- Words: "Nothing stands under or around the prompt but its box: no labels, hints or placeholder text (a tool for experts)."
- Rule: The open prompt has no labels, hints or placeholder.
- Note: AGENTS.md rule text.

### R063 — Markdown renders as typed

- Date: 2026-12-01. Source: AGENTS.md@main:134.
- Words: "the idea is that markdown renders as it's typed", "yes, the markers coming back when I edited there is what I had in mind", "I was just hoping for the basics, bold, cursive etc."
- Rule: The prompt renders basic inline Markdown as typed, its markers hidden and shown again when edited.

### R064 — Double-click quotes into the prompt

- Date: 2026-11-29. Source: AGENTS.md@main:133.
- Words: "Double click on text in the output window is supposed to add it to the prompt window as a quote, and then move my input cursor below it \n\n, so I can quickly quote and type a response OK?"
- Rule: A double-click on transcript text quotes it into the prompt and puts the caret below it.

### R065 — Double-click quotes the block

- Date: 2026-11-30. Source: AGENTS.md@main:133.
- Words: "double click -> quoting the block clicked.", "You double click on text in output window, it quotes it. THE END", "When I click on text in a cell of a table, I want just that cell."
- Rule: A double-click quotes the whole block clicked (a table: the one cell); no click opens anything instead.

### R066 — The quote shows rendered

- Date: 2026-11-30. Source: AGENTS.md@main:133.
- Words: "Can you please actually show the quote as a quote, inside my prompt window (at top)", "a rendered quote that is one unit (can be deleted with del)", "can go left/right across it with cursor etc."
- Rule: The prompt shows a quote rendered, as one unit the caret crosses and Delete removes; the text sent is `> ` Markdown.

### R067 — Quote look

- Date: 2026-11-30. Source: AGENTS.md@main:133.
- Words: "Please show them in the same minimal solid | to the left of all the text style (not as a bubble) when pasted into output window as well.", "Please do not do quoted text in bold when i double click in my prompt window, nor in my bubble after i go enter", "The quote in the prompt should align left with the cursor, not be set back further left.", "Less vertical spacing between quote text"
- Rule: A quote is a thin bar on the text's left edge, regular weight, muted ink, tighter line pitch, the same in prompt and transcript.

### R068 — Quote spacing

- Date: 2026-12-01. Source: AGENTS.md@main:133.
- Words: "This is too much vertical space" and "Can you also have the same spacing, in the prompt window, under the quote. When I double click to paste."
- Rule: A quote stands one quote gap from the text above and below it, in the prompt as in every bubble.

### R069 — A paste never waits

- Date: 2026-11-29. Source: AGENTS.md@main:282.
- Words: "it should load in background, and i should be able to type past it"; "of text, it should paste ABOVE the text, I write below"; "if it's still loading when I hit enter (or cmd-enter) it just slides into the next prompt box"
- Rule: Large pastes and files become attachments loaded off the frame thread; typing goes on past them.

### R070 — Images load in the background, once

- Date: 2026-12-02. Source: AGENTS.md@main:282.
- Words: "please these must both be in the background, and don't load the same image twice pls!"
- Rule: No frame waits on an image, and an image is loaded once.

### R071 — Image size

- Date: 2026-12-01. Source: AGENTS.md@main:283.
- Words: "no point having an image smaller than the space available, if it is actualyl larger than that... use it"
- Rule: An image takes the width available up to its own pixels.

### R072 — A click on an attachment does nothing

- Date: 2026-12-03. Source: AGENTS.md@main:283.
- Words: "eh... clicking on it removed it. please don't do that." / "no need for mouse only UI :)"
- Rule: A click on a waiting image or file does nothing; keys remove attachments.

### R073 — Bubble widths

- Date: 2026-12-03. Source: AGENTS.md@main:503.
- Words: "It seems you have set the AI to have a 50% width limit on text, but it's supposed to be 2/3rds", "The human text bubble is limited to 50%", "Both limits collapse when we are on smaller platforms like ipad and phone.", "max for human bubble is 50% on desktop/laptop."
- Rule: On desktop an AI reply wraps at two thirds of the column and a person's bubble at most half; on iPad and iPhone both take the whole width.
- Note: The first three fragments are 2026-12-02, the last 2026-12-03.

### R074 — Balanced bubbles

- Date: 2026-12-02. Source: AGENTS.md@main:503.
- Words: "what width balances all paras best", "considering all lines", "you should wholistically balance the whole thing."
- Rule: A sent bubble takes the one width that balances all its lines.

### R075 — Quotes reflow to balance

- Date: 2026-12-03. Source: AGENTS.md@main:503.
- Words: "This text bubble formatting is wrong.", "I have no problem if you reformat a quote so it fits, balances whatever.", "it's not actually fixed width pre-formatted. it's just being shown that way."
- Rule: A quote in a bubble reflows and balances like any text.

### R076 — Bubbles above a long bar

- Date: 2026-12-05. Source: live.
- Words: "I guess, maybe if you go past 50% then we need to put the human bubbles above it? That's OK when you do that."
- Rule: The person's bubbles that share the bar's row move to the line above once the bar passes 50% of the row (configurable).

### R077 — Caret is a one-pip bar out of phase

- Date: 2026-11-30. Source: src/scanner_glow.h@v1.0.19:233.
- Words: "make the prompt orange equivalent to a one pip knight rider bar (but have it out of phase, thanks!)"
- Rule: The caret is one orange lamp of the scanner, pulsing half a cycle out of phase with it.

### R078 — Caret lines up with the first pip

- Date: 2026-11-30. Source: src/view.cpp@v1.0.19:266.
- Words: "lines up vertically with the first pip in the knight rider bar always"
- Rule: The caret stands on the same left edge as the bar's first cell.

### R079 — Prompt history

- Date: 2026-12-04. Source: AGENTS.md@main:128.
- Words: "In the prompt window, if the prompt is empty, can you plesae make up/down select through a list (with repeat) of things I have typed", "eg. history", "no wrap", "(no wrap around past top to bottom in history)", "history is per-AI tab, per-session."
- Rule: Up/Down in an empty prompt step through the session's sent prompts, with repeat, no wrap, per tab and session.

### R080 — Up/Down never switch the account

- Date: 2026-12-02. Source: AGENTS.md@main:148.
- Words: "I want to remove the fast up/down switching. It's too easy for a casual user to accidentally do it, unintended."
- Rule: No arrow key or chord switches the account; plain Up/Down move the caret by a displayed line.


## Knight rider bar

### R081 — The bar is the feel of the AI

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "The design of the knight rider bar and how it works is also important. It is the feel of the AI." "esp. the nudge, the cosmetics, the nice stuff it does to avoid poking an AI over and over while giving the human immediate feedback."
- Rule: The bar, its nudge and its cosmetic feedback are specified exactly: immediate feedback for the person without poking the AI again.

### R082 — Pips come and go whole

- Date: 2026-11-30. Source: AGENTS.md@main:207.
- Words: "Sometimes when new pips are added, or removed, the knight rider bar seems to judder a little bit. Please just add/remove pips as a whole, don't do anything else."
- Rule: A lamp appears or goes whole at the strip's end; nothing else moves or tweens.

### R083 — The sweep keeps its time

- Date: 2026-11-30. Source: AGENTS.md@main:207.
- Words: "it should be tracked as a function of time so I can return and it is not reset to left."
- Rule: The sweep is a function of the time since the AI began working, kept per AI.

### R084 — Glow

- Date: 2026-11-30. Source: AGENTS.md@main:208.
- Words: "Can you add some glow around the cursor, and the knight rider bar", and "Give it the 80s knight rider vibe"
- Rule: The lamps, the state cursor and the caret glow like incandescent lamps.

### R085 — Ease, not linear

- Date: 2026-11-30. Source: src/scanner_glow.h@v1.0.19:35.
- Words: "the constant time looks terrible. Please go back to ease-in"
- Rule: The shipped sweep eases (half cosine), never constant speed.

### R086 — No phantom lamps

- Date: 2026-12-01. Source: src/scanner_glow.h@v1.0.19:141.
- Words: "In Stella I am still seeing phantom flashes of cells in the knight rider bar for a few frames", "I really want this to be fixed. It looks terrible."
- Rule: A lamp count change shows only after it has held (`scanner_count_hold`), so no lamp flashes for a moment.

### R087 — The nudge flashes

- Date: 2026-12-01. Source: src/scanner_glow.h@v1.0.19:171.
- Words: "can you make the whole knight rider display flash bright then quickly fade on the nudge too?" and "reset it to left of sweep."
- Rule: On the nudge every lamp flashes bright, fades, and the sweep restarts from the left.

### R088 — Longer flash

- Date: 2026-12-01. Source: docs/policy.md@v1.0.19:1163.
- Words: "make the flash longer for the interrupt prompt. Make it 4X longer."
- Rule: The nudge flash's fade was made four times longer (shipped `scanner_nudge_seconds` 0.3).

### R089 — Flash, dark, sweep

- Date: 2026-12-02. Source: AGENTS.md@main:202.
- Words: "extend the nudge so it flashes, then goes dark, before restarting the knight rider sweep left to right (after the sound finishes basically)."
- Rule: The nudge flashes, goes dark for the sound's length, then the sweep restarts from the left.

### R090 — Shorter dark

- Date: 2026-12-02. Source: docs/policy.md@v1.0.19:1163.
- Words: "reduce the delay after nudge before it goes to scanning again on knight rider to 25% of current time"
- Rule: The dark after the nudge is a quarter of what it was (shipped `scanner_nudge_dark_seconds` 0.055).

### R091 — The nudge is a press

- Date: 2026-12-02. Source: AGENTS.md@main:202.
- Words: "the nudge is only when i go enter with empty prompt and nothing queued", "it should correspond to a press, not a hold of enter"
- Rule: The nudge plays once per press, never on key repeat.

### R092 — Full width

- Date: 2026-12-05. Source: live.
- Words: "there is no need to limit the knight rider bar like this" / "Unless you are truly at the right of the screen, then you do :)"
- Rule: The bar has one lamp per active agent across the full width of its row; only lamps past the right edge are not drawn.
- Note: Bar width cap superseded on 2026-12-06 by **R245** and **R246** (capped at `<= 2/3` row width / `66.666667%`, matching AI reply text).

### R093 — No count caption; /agents

- Date: 2026-12-05. Source: live.
- Words: "OK cut the 100/55/56 thing. Just let me go /agents and you print out how may you have, OK?"
- Rule: The bar has no count caption; the command `/agents` answers in one bubble with the number of active agents, like `/usage`.
- Note: Supersedes the same day's earlier ruling on a count caption at the bar's end, which is void and not listed. On 2026-12-06, **R245** and **R246** restore the little grey `+N` `CaptionBubble` overflow pill to the right when cells are clipped at the `2/3`-row (`66.666667%`) cap, while `/agents` remains.

### R094 — Command-N shows the AI at work

- Date: 2026-12-04. Source: AGENTS.md@main:364.
- Words: "Please always go to activity of the AI in the knight rider pip while you are loading that AI in the new session. always flashing like active. otherwise, seems like not working, doing anything."
- Rule: From Command-N's press until the server answers the create, the new page's cursor is the AI at work.


## Transcript

### R095 — The server writes nothing into a conversation

- Date: 2026-12-04. Source: AGENTS.md@main:279.
- Words: "remove arll these, log only."; then "i care nothing about what you tell AIs. I'm talking only about what i see."; then "if the AIs find the information useful, send it."
- Rule: Server events and confirmations go to the log, never into what the person sees.
- Note: Said of "The goal was not set: ...", "The goal command was not taken by ...", "Could not sign in to ...", "The nexus server started again at ..." and "The reply was cut short: ...".

### R096 — No noise lines

- Date: 2026-12-01. Source: policy/rules/client/window.star@v1.0.19:132.
- Words: "Please do not show me noise like this"
- Rule: A line never says only that something was a command or was not sent.

### R097 — Hide mode

- Date: 2026-11-30. Source: AGENTS.md@main:136.
- Words: "Can you please implement a mode where I can toggle hide for all non-AI responses", "if I go cmd-h", "Hide all the AI notes from other AIs", "Make hide the default."
- Rule: Command-H toggles hide mode, on by default.

### R098 — What hide mode hides

- Date: 2026-11-30. Source: AGENTS.md@main:139.
- Words: "OK so hide mode does not apply to informational responses", "It's meant to hide AI to AI talk and chatter", "and AI command line stuffs"
- Rule: Hide mode hides AI-to-AI talk, chatter and command-line activity, never what is aimed at the person.

### R099 — Peer talk shows nothing

- Date: 2026-12-02. Source: AGENTS.md@main:140.
- Words: "i'm totally OK with this."; "i don't need or want to see 3 messages with stella"
- Rule: In hide mode peer talk shows nothing, not even a count line.
- Note: The first fragment is 2026-12-01, the second 2026-12-02. Refined 2026-12-06 by **R254** (v1.0.42): stock `transcript_style.hide_mode.peer_talk` changed from `"fold"` to `"show"` so AI prose in peer turns stays visible while bus messages and tool calls remain hidden.

### R100 — Dashboard load errors

- Date: 2026-11-29. Source: AGENTS.md@main:143.
- Words: "that's a nasty error message there (long and farty)"
- Rule: A failed dashboard load is one short centred line; the detail goes to the log.

### R101 — Centred caption lines

- Date: 2026-11-29. Source: src/view.cpp@v1.0.19:8146.
- Words: "IT IS NOT VERTICALLY CENTERED"
- Rule: The tab's status lines (connecting, failed) are centred in the whole window.

### R102 — Out of credits bubble

- Date: 2026-11-30. Source: AGENTS.md@main:143.
- Words: "It is important to show a dark red bubble "Out of credits" with bold white text when an AI is out of credits.", "This is a regular output bubble, align left.", "but you can outline it thin with a nice red outline if you want.", "if we are no longer out of credits, return to blue and remove the "Out of credits" bubble", "if you can show something nice as well in the bubble like "Resets at <date and time>" that would be cool too :)", "This part should not be bold."
- Rule: Out of credits is one dark-red, left-aligned bubble with bold white text and a thin red outline, its reset time not bold; it goes when credits return (immediately upon live non-errored `Text`, `Tool`, or `ChildAgents` progress as well as `Done(Ok)`, R247).

### R103 — Out of credits is a status display

- Date: 2026-11-30. Source: AGENTS.md@main:147.
- Words: "that's not output, it's a status display.", "Please make the email address the second line in the middle, not bold.", "I don't need to see a red cursor when out of credits. No cursor is fine. Out of credits bubble is the only status display i need to see what's happening.", "red prompt is just a convenient way to signal ai is broken somehow", "If I go "/clear" it should clear everything, but then put the "Out of credits" bubble there"
- Rule: Out of credits shows no cursor at rest; the bubble alone is the status, its email the second line, not bold, and it survives `/clear` (refined 2026-12-06 by **R247** and **R257**: prompt send and trying turns hide the bubble and pulse the blue working cursor from Frame 1, and any sibling session answering clears the account).

### R104 — The bubble names its account

- Date: 2026-11-30. Source: AGENTS.md@main:146.
- Words: "Out of credits on <account email>"
- Rule: The "Out of credits" bubble's first line names the account and keeps its reset time.

### R105 — Every harness shows out of credits the same

- Date: 2026-12-02. Source: AGENTS.md@main:145.
- Words: "All harnesses should show that", "they shouldn't tell me they are out of credits in the text", "Claude is already perfect. don't break it. that's the template"
- Rule: Every harness reports out of credits with the same red bubble, never in the text.

### R106 — A run of switches is one bubble

- Date: 2026-12-01. Source: AGENTS.md@main:469.
- Words: "When i switch accounts, can you make them just a status notification that replaces the previous one, not stacking like this?", "obviously, if I actually type some stuff and engage with the AI and the AI works then yes, sure stick it in the history. good."
- Rule: A switch replaces the switch just above it when nothing is shown between; one the person then works after stays.

### R107 — Compaction is shown

- Date: 2026-12-01. Source: AGENTS.md@main:470.
- Words: "I don't recall ever seeing 'Compacting...' in any AI sessions inside nexus. Perhaps we should be aware of this?"
- Rule: A harness's compaction shows as one bubble, "Compacting…" then "Compacted" (colour: R036).

### R108 — No popup on a work group

- Date: 2026-11-30. Source: AGENTS.md@main:135.
- Words: "I did not ask for or want a popup."
- Rule: A click on a work group opens nothing.

### R109 — Headings sit close

- Date: 2026-12-03. Source: src/window_app.h@v1.0.19:241.
- Words: "I dislike the big spaces between the headings and the bulleted lists"
- Rule: A heading sits close to what is under it (Markdown spacing in line pitches).

### R110 — The goal display

- Date: 2026-12-02. Source: AGENTS.md@main:416.
- Words: "It should be a visual outline, of ONLY THE GOAL TEXT", "nothing but the text of the goal!!!!", "You know what, put the goal TOP center.", "inside the output window.", "give it spacing if we're close to the line", "bold.", "white.", "outline is the glowing prompt color. (orange).", "it can be at most 1/3rd of the display."
- Rule: The active goal is its text alone, bold white, top centre in the output, outlined in the caret's glowing orange, at most a third of the area.

### R111 — App responses (rule text)

- Date: 2026-11-27. Source: AGENTS.md@main:424.
- Words: "Visible app responses are compact left-aligned dark conversation bubbles with white text and Markdown formatting, including `/model`, `/info` and `/help`"
- Rule: Answers to the person's commands are compact left-aligned dark bubbles with white Markdown text.
- Note: AGENTS.md's wording of the owner's 2026-11-27 decision.


## Cards and menus

### R112 — Modals are rounded

- Date: 2026-12-04. Source: AGENTS.md@main:256.
- Words: "Always rounded rectangle dialog. not square."
- Rule: Every modal and everything painted in it is a rounded rectangle, by code.

### R113 — Modals are one thing

- Date: 2026-12-04. Source: AGENTS.md@main:257.
- Words: "There should be standardized code that can just be called by starlark to create these type of model dialogs", "All modals should be one thing, with configuration passed in from starlark", "it shouldn't be a big lift. if it is, then the code isn't structured right.", "There should be no duplication across different models."
- Rule: A confirm modal is a Starlark declaration drawn by one card in C++, with no per-modal code.

### R114 — The question alone

- Date: 2026-12-04. Source: AGENTS.md@main:257.
- Words: "no rounded yes/no buttons", "just the question.", "enter/esc are implicit.", "we are MINIMAL here"
- Rule: A shipped modal is the question alone: no buttons, no close box; Enter is yes, Escape is no.

### R115 — The modal outline

- Date: 2026-12-02. Source: src/view.cpp@v1.0.19:1397.
- Words: "Please do a pulsing orange thick outline, like the cursor OK?" / "This indicates full modal."
- Rule: A card that takes all input has a thick outline pulsing in the caret's orange.

### R116 — Modals centred in the whole window

- Date: 2026-12-03. Source: AGENTS.md@main:258.
- Words: "this has been a continual thing you regress on. I want ALL modal popups to have code that makes them centered horizontally and vertically across the ENTIRE SCREEN"
- Rule: One function centres every modal across and down the entire window.

### R117 — Disconnected is centred

- Date: 2026-11-29. Source: AGENTS.md@main:258.
- Words: "Please make sure "Disconnected" is vertically aligned in the whole screen y middle", "all popups should be that way"
- Rule: The Disconnected card, like every popup, is centred in the whole window.

### R118 — The Disconnected card

- Date: 2026-11-29. Source: AGENTS.md@main:210.
- Words: "The client should go back into a disconnected state if this happens", "Just put up "Disconnected" in the center of each tab in a pop up.", "(dashboard and AIs, terminals should still work)"
- Rule: A second after the link is lost, dashboard and AI tabs show one still "Disconnected" card; terminals keep working.

### R119 — Disconnected is modal within its tab

- Date: 2026-11-30. Source: AGENTS.md@main:211.
- Words: "It shouldn't do that. Disconnected popup should be *MODAL*", "Modal within the current tab. I can still switch to other tabs, cmd-t, cmd-w", "oh and teh ESC doesn't dismiss the modal, in this case, it has no cancel. ESC = hide overlay", "The cursor should not show, let alone pulse (prompt window has no input focus...)", "It should not update, just hold and render what it has..."
- Rule: Under the Disconnected card nothing reaches the tab; Enter leaves the draft; tab keys, Command-T/W, Escape (hide) and the hotkey still work.

### R120 — The ask card

- Date: 2026-12-03. Source: src/view.cpp@v1.0.19:6989.
- Words: "It could be just a simple wide rounded box with one text and a big entry dialog.", "as soon as you paste the code in, the modal disappears"
- Rule: A code-entry ask is one wide rounded card with one line and a big field, gone the moment the code is pasted.

### R121 — No wait before a dialog closes

- Date: 2026-12-03. Source: policy/rules/client/window.star@v1.0.19:866.
- Words: "There should not be things where we sit and wait for a RTT before closing a dialog on some input."
- Rule: A dialog closes on the input, never after a server round trip.

### R122 — The sign-in card is the account picker

- Date: 2026-12-03. Source: policy/rules/client/accounts.star@v1.0.19:34.
- Words: "it's the same as "/select" innit"
- Rule: The sign-in card is the account picker itself (now `/account`, R153).

### R123 — Sign-in carries no status text

- Date: 2026-12-01. Source: AGENTS.md@main:471.
- Words: "nexus says 'sign in with this account', i go to the browser and sign in to that account. the end.", "Stop with the silly cross-account shit.", "Stop showing me status text in the popup"
- Rule: A sign-in keeps its login under its own account and its card shows no status text.

### R124 — Select or log in

- Date: 2026-12-02. Source: AGENTS.md@main:260.
- Words: "select if you can, log in if you can't"
- Rule: Enter on an account in the picker switches to it, signing it in first if needed.

### R125 — The help sheet

- Date: 2026-12-01. Source: AGENTS.md@main:426.
- Words: "I suggest a full screen popup over the whole page, with cancel on ESC to leave it. And separate out a nice display of the slash commands and the keyboard commands, grouped nicely by function if possible.", "If it doesn't fit on one page, make it scrollable.", "Make it dynamically laid out (different screen sizes...)", "Make it very clear and easy to read and scan"
- Rule: `/help` is a sheet listing commands and keys grouped by function, laid out for the window and scrolling when it does not fit.

### R126 — The help sheet is a compact modal

- Date: 2026-12-02. Source: AGENTS.md@main:432.
- Words: "Can we make the help dialog more compact. Maybe even cut out the logo at the top.", "Maybe just fit it in as a popup over the overlay?", "make sure it's modal, esc to cancel, and it does 50% darken the rest of the app.", "fully model. nothing until you esc.", "so greys out everything, even tabs"
- Rule: The help is a compact card, no logo, over the whole window darkened 50%, fully modal until Escape.

### R127 — Help title top left

- Date: 2026-12-03. Source: policy/rules/client/window.star@v1.0.19:375.
- Words: "It should be in the top left mate"
- Rule: The help sheet's title (the running version) stands top left.

### R128 — Keys shown as on the keyboard

- Date: 2026-12-02. Source: AGENTS.md@main:439.
- Words: "When you are on a mac, you should show keys as on a mac.", "or on mac, shift-return :)", "again cmd-delete", "i have to whatever that key is on the left on my mac keyboard mate"
- Rule: Keys are shown as the keyboard prints them: on a Mac modifier symbols and keycap words, never menu glyphs.

### R129 — No sidebar; a menu under the tab

- Date: 2026-12-04. Source: AGENTS.md@main:349.
- Words: "I don't want a sidebar for session selection. More like a menu, underneath the tab for that AI see?" and "save screen space"
- Rule: An AI's sessions drop down in a menu under its tab, never a sidebar or column.

### R130 — Command-Up/Down open the session menu

- Date: 2026-12-04. Source: AGENTS.md@main:352.
- Words: "OK cmd-up/down should show the menu under the AI, and select it there, so i know which session i'm using", "i then press enter to select", "or esc to abort"
- Rule: Command-Up/Down open the session menu with the shown session lit and move the light; Enter shows it; Escape closes, changing nothing.

### R131 — The session menu does not wrap

- Date: 2026-12-04. Source: AGENTS.md@main:352.
- Words: "up/down might not wrap either, i'll have to see how it feels. maybe it should not wrap. yes."
- Rule: In the session menu the light stops at the top and bottom rows.

### R132 — The session menu wraps

- Date: 2026-12-04. Source: AGENTS.md@main:352.
- Words: "i want the up/down to wrap around, not clamp on sessions"
- Rule: The session menu's Up/Down wrapped (superseded).
- Superseded by R131.

### R133 — Held Up/Down repeat in the menu

- Date: 2026-12-04. Source: AGENTS.md@main:352.
- Words: "repeats don't work in session menu up/down"
- Rule: A held Up or Down keeps stepping on key repeat, stopping at the ends.

### R134 — Plain Left/Right are not menu keys

- Date: 2026-12-04. Source: AGENTS.md@main:353.
- Words: "new design for tab left/right -- skip the left/right without cmd"
- Rule: With the session menu open, plain Left and Right do nothing.

### R135 — The menu follows Command-held tab keys

- Date: 2026-12-04. Source: AGENTS.md@main:353.
- Words: "holding cmd, if you go left/right, and you already have an ai session menu open, for each AI tab you select, open its session menu too when selected. close when not selected. stick with standard cmd-left/right behavior (all tab groups)", "correct.", "when i go cmd-1/2/3, if i have had a session menu up, and have not let go of cmd, and the tab selected is an AI, open its session menu. thx"
- Rule: While Command stays held after the menu was open, tab keys move as always and the menu opens under each AI tab selected.

### R136 — Command-N works over the menu

- Date: 2026-12-04. Source: AGENTS.md@main:354.
- Words: "even while I have the menu open for the AI session menu, cmd-N should work"
- Rule: The bindings in `session_menu_passes` (new session, archive, help, tab keys) still run over the open menu.

### R137 — The session menu is rounded

- Date: 2026-12-04. Source: AGENTS.md@main:355.
- Words: "Can you please make the AI tab session menu rounded"
- Rule: The session menu's box and its end rows are rounded.

### R138 — The session menu joins its tab

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "all inner and outer edges rounded as the two join"
- Rule: The session menu is drawn as one bubble with its tab, every inner and outer edge rounded where they join.
- Note: Same words as the design-language ruling (R020).

### R139 — A click on the selected tab opens the menu

- Date: 2026-12-04. Source: AGENTS.md@main:357.
- Words: "it should be the click when the tab is already selected", "keep the current sessions clean", "sessions are strictly in the order of creation, newest at top"
- Rule: On a desktop, a click on the selected AI tab opens its live sessions, newest at the top, in creation order.

### R140 — Command-M opens the model picker (rule text)

- Date: undated. Source: AGENTS.md@main:129.
- Words: "Command-M opens the selected AI's model picker and Command-E its effort picker, on its open prompt"
- Rule: Command-M and Command-E open the model and effort pickers; the draft stays.
- Note: AGENTS.md rule text.


## Sessions and commands

### R141 — Several sessions per AI

- Date: 2026-12-04. Source: AGENTS.md@main:216.
- Words: "Several sessions may be with one AI at once"
- Rule: One AI may have several live sessions, each with its own transcript, prompt, draft and settings.
- Note: AGENTS.md's wording of the owner's 2026-12-04 decision.

### R142 — The tab is the AI's name alone

- Date: 2026-12-04. Source: AGENTS.md@main:357.
- Words: "Please NEVER show any details in the tab bar about the session name", "Always, only the AI name", "be it Rowan or Claude or whatever"
- Rule: An AI's tab shows the AI's name alone, never a session's name, number, count or state.

### R143 — /name is silent when it sets

- Date: 2026-12-04. Source: AGENTS.md@main:358.
- Words: "Dont't show me this", "i don't want to see shit like that."
- Rule: Setting or clearing a session's name writes nothing into the transcript.
- Note: Said of the line "This session is named “inky”."

### R144 — /name

- Date: 2026-12-05. Source: relayed.
- Words: none verbatim; relayed in substance (see note).
- Rule: Bare `/name` changes nothing and answers with the current name in one bubble, like `/usage`; `/name <text>` sets it silently; `/name clear` clears it silently.
- Note: Relayed in substance; no verbatim words. Replaces AGENTS.md@main's "`/name` alone clears it back".

### R145 — Command-N is instant

- Date: 2026-12-04. Source: AGENTS.md@main:362.
- Words: "Do not even show "a new session with rowan is being made" just queue up anything i type and enter in prompt the end.", "never print this", "When i go cmd-N, the new session should be INSTANT", "no RTT, no delay", "no wait for ready."
- Rule: Command-N shows the new session at once, typable, with no line and no wait for the server or the driver.

### R146 — Command-N makes one

- Date: 2026-12-04. Source: AGENTS.md@main:351.
- Words: "cmd-n does not repeat if held" / "only create on initial press. thanks"
- Rule: Command-N makes one session on the press, never on key repeat.

### R147 — Let's begin

- Date: 2026-12-04. Source: AGENTS.md@main:363.
- Words: "When I load a new session with cmd-n, please implicitly put in as if i typed it "Let's begin"", "Do not call the session let's begin :)", "it is new session until i actually type something"
- Rule: Command-N's session is sent `ui_text.session_new_prompt` ("Let's begin") as the person's first prompt, which never names it.

### R148 — Command-W archives after asking

- Date: 2026-12-04. Source: AGENTS.md@main:257.
- Words: "Archive session?" and "press enter, yes. cancel no."
- Rule: Command-W on an AI tab with two or more live sessions asks "Archive session?" (Enter yes, Escape no) and archives.

### R149 — Ask only when dirty

- Date: 2026-12-04. Source: AGENTS.md@main:360.
- Words: "so there is a dirty flag per-session, and if not dirty, no confirm", "When is the cmd-w on dirty not going to prompt?", "on not dirty.", "there is only archive"
- Rule: Command-W asks only for a dirty session; a clean one is archived at once; archiving is the only close.

### R150 — Switching back is instant

- Date: 2026-12-04. Source: AGENTS.md@main:361.
- Words: "the old session should maintain its contents so i can switch to it instantly."
- Rule: Each AI tab keeps the contents of sessions it left, so switching back is instant.

### R151 — Command-W on a new session

- Date: 2026-12-04. Source: AGENTS.md@main:365.
- Words: "When I go cmd-N, i am not allowed to have cmd-W work, until the new session has initialized or done something (yet it still makes noise). please always, immediately, close that new session window, clean it up in the background as needed. user input cmd-w must have instant feedback."
- Rule: Command-W on a new session's page closes it at once, whatever the server has done; cleanup runs in the background.

### R152 — Command-L loads

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "command-l = LOAD"
- Rule: Command-L is Load: it brings an archived session back.

### R153 — /account

- Date: 2026-12-04. Source: docs/policy.md@main:1051.
- Words: "which is a much better name"
- Rule: `/account <email>` is the sole account command (`window.star:110`, PR #1060 removed `/select` completion); `/select`, `/switch` and `/login` each answer "Use /account <email>."
- Note: The source reads: change "/switch" to "/account", "which is a much better name".

### R154 — Commands work in every state

- Date: 2026-11-30. Source: AGENTS.md@main:137.
- Words: "also, while i was stuck in out of credits, /info didn't work", "you should think about all the slash commands and which ones MUST wowrk even when out of credits.", "I'd prefer if you just queue these up or discard them. I don't need chatty responses."
- Rule: Every nexus command runs out of credits, signed out and mid-turn; commands that need the model are queued or dropped, with no chatty answer.

### R155 — /info and /model always work

- Date: 2026-11-30. Source: AGENTS.md@main:138.
- Words: "I just need info to always work so i can see what's up. it's the lack of visibility that is confusing.", "I don't want the model change stuff printing"
- Rule: `/info` and `/model` run at once in any state, never sent to the AI, and a model change prints nothing.

### R156 — A switch checks the new account

- Date: 2026-12-01. Source: AGENTS.md@main:148.
- Words: "when you switch, could you please check to see if the account has credits -- and if it does, go to a blue prompt (knight rider), otherwise, update the 'Out of credits' red dialog for the latest selected account."
- Rule: The person's account switch asks for the new account's credits: credits mean the blue working prompt, none update the red bubble.

### R157 — /close (rule text)

- Date: undated. Source: AGENTS.md@main:215.
- Words: "A person closes a session with `/close` and its confirm"
- Rule: `/close` and its confirm close a session; the server decides.
- Note: AGENTS.md rule text.

### R158 — Command-Escape always stops (rule text)

- Date: undated. Source: AGENTS.md@main:200.
- Words: "Command-Escape always sends a stop to the server, whatever the window shows"
- Rule: Command-Escape always sends a stop; the window never filters it.
- Note: AGENTS.md rule text.


## Keys

### R160 — Escape backs out one context

- Date: 2026-11-11. Source: AGENTS.md@main:346.
- Words: "Escape always backs out one context: a pop-up, the session menu, a drag. The last context is the overlay itself, so only with nothing else open does Escape hide it."
- Rule: Escape leaves the innermost context; only with nothing open does it hide the overlay; terminals get Escape.
- Note: AGENTS.md "Decided by the owner, not yet built (2026-11-11)".

### R161 — Escape on a terminal (rule text)

- Date: undated. Source: AGENTS.md@main:96.
- Words: "On a terminal tab, Escape always goes to the terminal: vim, shells and agents need it."
- Rule: On a terminal tab Escape always goes to the terminal.
- Note: AGENTS.md rule text.

### R162 — Command by position

- Date: 2026-12-02. Source: AGENTS.md@main:342.
- Words: "they should be on the button just to the left of space"
- Rule: nexus's chords use the key just left of the space bar: Command on macOS, Alt on Linux and Windows.

### R163 — Mac-isms translated

- Date: 2026-12-02. Source: AGENTS.md@main:342.
- Words: "yes we translate mac-isms, to windows-isms"
- Rule: Only OS conventions are translated (Command-Q's hide is Alt+F4 on Windows).

### R164 — Mac mode

- Date: 2026-12-02. Source: AGENTS.md@main:343.
- Words: "I would like a mode personally (mac mode), where on windows and PC, all editing uses ALT instead of CTRL", "so it feels the same", "Make it on by default."
- Rule: On Windows and Linux text editing is the Mac's by key position, on by default.

### R165 — Keys act on the press

- Date: 2026-12-04. Source: src/frame_host.cpp@v1.0.19:2550.
- Words: "it really should be keyed only on PRESS"
- Rule: A key binding fires on the physical press only, never on key repeat.

### R166 — Tab switching may repeat

- Date: 2026-12-04. Source: policy/rules/client/window.star@v1.0.19:1083.
- Words: "for tab switching, it's OK to let them race"
- Rule: The tab-switching chords (`repeating_keys`) run again on each repeat of a held key.

### R167 — Command-Option-Up/Down scroll to the ends

- Date: 2026-12-02. Source: AGENTS.md@main:350.
- Words: "we cant use cmd-up/down because that top/bottom of output window"
- Rule: Command-Option-Up/Down scroll an AI tab's transcript to its top and bottom (Command-Up/Down now belong to the session menu).

### R168 — Command-Left/Right (rule text)

- Date: undated. Source: AGENTS.md@main:371.
- Words: "Command-Left/Right select the tab to the left or right: navigation, on every tab."
- Rule: Command-Left/Right select the tab to the left or right.
- Note: AGENTS.md rule text.

### R169 — Command-1 to Command-0 (rule text)

- Date: undated. Source: AGENTS.md@main:117.
- Words: "Command-1 to Command-0 select tabs 1 to 10 in the strip's current order. Command-1 is the sprint tab, and pressing it also takes the board back home."
- Rule: Command-1 to Command-0 select tabs 1 to 10; Command-1 also takes the board home.
- Note: AGENTS.md rule text.

### R170 — Command-T and Command-W on terminals (rule text)

- Date: undated. Source: AGENTS.md@main:120.
- Words: "Command-W closes the tab showing if it is a terminal, and the previous tab in its group shows, then the next if at the left edge, then the previously selected open tab once the group is empty."
- Rule: Command-T opens a terminal; Command-W closes a terminal tab and shows its neighbour.
- Note: AGENTS.md rule text.

### R171 — Text scale (rule text)

- Date: undated. Source: AGENTS.md@main:122.
- Words: "Command-plus (with or without Shift) and Command-minus change the text scale for every tab at once, in steps of 0.1 from 0.5 upward. Everything scales together: text, spacing and radii."
- Rule: Command-plus/minus scale every tab's text, spacing and radii together.
- Note: AGENTS.md rule text.

### R172 — Command-Q hides (rule text)

- Date: undated. Source: AGENTS.md@main:89.
- Words: "Command-Q hides the macOS overlay, and Alt+F4 the Windows one (Windows' key for the same act), and it keeps its server connection active."
- Rule: Command-Q (Alt+F4 on Windows) hides the overlay and keeps the connection.
- Note: AGENTS.md rule text.

### R173 — --windowed (rule text)

- Date: undated. Source: AGENTS.md@main:88.
- Words: "`--windowed` gives an ordinary opaque window instead, in which Escape does nothing."
- Rule: `--windowed` gives an ordinary opaque window in which Escape does nothing.
- Note: AGENTS.md rule text.

### R174 — Dialogs keep native focus (rule text)

- Date: undated. Source: AGENTS.md@main:259.
- Words: "Opening a dialog must not transfer native keyboard focus and trigger hiding."
- Rule: A dialog stays inside the overlay's window and never moves native focus.
- Note: AGENTS.md rule text.

### R210 — No proposed keys except Command-L

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "I don't want anything in the table above except cmd-L"
- Rule: Of the keys proposed for actions without one, only Command-L (Load) is wanted; the other actions get no key.
- Note: said of the proposed key table (part 10, 10.10). Narrows R019 for those actions; see R211.

### R211 — Off the main path, ask your AI

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "It's OK to have some things that aren't keyboard, if they are off the main path, and the way to use them is talking with your AI"
- Rule: The main path is keyboard-first; an action off the main path may have no key, and the person reaches it by asking their AI.

### R212 — The keyboard-first ladder

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "keyboard first: hotkeys for common things -> /slash commands -> talking with your AI"
- Rule: Common actions have hotkeys; less common ones are slash commands; the rest are done by asking the person's AI. Every action sits on one tier.

### R213 — Configuration is by talking with your AI

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "There's another rule. Configuration is not done by UI, or by slash commands, but by talking with your AI."
- Rule: Vanilla nexus has no settings screens and no configuring commands; look, sounds, keys, behaviour, defaults and account or AI settings change by asking the person's AI, which edits them through nexus's tool.

### R214 — Slash commands are things to do

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "See how the slash commands we have right now are things to do once configured, not configuration."
- Rule: A slash command acts on or asks about the current session; it never changes nexus's configuration.

### R215 — A rule for vanilla

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "This is a rule for vanilla nexus."
- Rule: R213 and R214 describe vanilla nexus; a fork or a person's customization may add settings screens or configuring commands.

### R216 — A session's output window is its own

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "Everything inside the output window of a session, belongs to that session." Said of the knight rider bar: "each session should have its own knight rider bar, position and pip count". Then: "Notice that the prompt window however, is separate :)". And: "I should actually be able to queue up stuff in one session, switch to another, queue up stuff in that session, switch back and between, and the queues remain there, inside each session."
- Rule: Every piece of state shown in a session's output window belongs to that session, and switching sessions restores it exactly; that includes its held, sending and sent-and-unread bubbles. Only the prompt field and its draft are the separate prompt window.


## Sound

### R175 — One sound per press

- Date: 2026-12-02. Source: AGENTS.md@main:180.
- Words: "i get stacking sounds, which clip"
- Rule: One sound per press, never on key repeat; a new sound cuts the old with a 5 ms fade and repeats are ducked.
- Note: LOCKED, "Prompts and sending" rule 4.

### R176 — The output stays open

- Date: 2026-12-02. Source: AGENTS.md@main:181.
- Words: "keep the stuff open." / "don't close it every time you play a sound"
- Rule: The sound output stays open between sounds.
- Note: LOCKED, "Prompts and sending" rule 5.

### R177 — Escape out of a modal

- Date: 2026-12-03. Source: AGENTS.md@main:99.
- Words: "Feels like we should have a consistent sound when you esc backout of a modal popup"
- Rule: Escape out of any modal plays `sounds.cancel` once, on the key.

### R178 — The cancel cue lets go

- Date: 2026-12-04. Source: AGENTS.md@main:99.
- Words: "the escape sound is too solid", "it feels too much like something was done. whereas, it was selected that something is NOT done", "cancel-c5 but lower pitched", "octave below new"
- Rule: The cancel cue is a thin falling tone that never lands (285 Hz, 60 ms).

### R179 — One pair of modal cues

- Date: 2026-12-04. Source: AGENTS.md@main:257.
- Words: "there should be a standard sound when pressing enter on the accept close session, and the esc close session, shared across all dialogs when you go enter, vs. esc"
- Rule: Every modal plays the same accept cue on yes and `sounds.cancel` on no; a close plays the close cue in place of accept, never both.

### R180 — The close cue

- Date: 2026-12-04. Source: AGENTS.md@main:97.
- Words: "we should have a sound for cmd-w, same for on tabs when closed, and AI session when closed. iconic, for closing a session, and distinct from other sounds."; "please don't play the close overlay sound when i go cmd-w on an ai session"; "that's really confusing."
- Rule: Closing a tab or session plays `sounds.session_close` once on the press, distinct from every other cue and never the overlay's close.

### R181 — The close cue falls

- Date: 2026-12-04. Source: AGENTS.md@main:97.
- Words: "for the cmd-w sound, the second sound should be lower than the first ok"
- Rule: The close cue is high, then unmistakably low.

### R182 — The new-session cue

- Date: 2026-12-04. Source: AGENTS.md@main:98.
- Words: "cmd-n should have a sound too", "rising in tone", "chick-ah", "ah is up"
- Rule: Command-N plays `sounds.session_new` once on the press, a rising cue.

### R183 — No click in the new-session cue

- Date: 2026-12-04. Source: AGENTS.md@main:98.
- Words: "remove the high click from the cmd-n session. rest is ok"
- Rule: The new-session cue is one short rising note with no click before it.

### R184 — The session menu opens with the step tink

- Date: 2026-12-04. Source: src/view.cpp@main:9678.
- Words: "play the up/down tink when you first open the session menu"
- Rule: Opening the session menu plays the step cue, never the overlay's open cue.

### R185 — No cue when nothing changes

- Date: 2026-12-04. Source: AGENTS.md@main:352.
- Words: "if i go up/down in the menu, but no selection is change, do not play the tink sound. this applies to all up/down menus. and all left/right tab selection :)"
- Rule: A step that moves no selection, in any menu or tab selection, plays nothing.

### R186 — Picking always sounds

- Date: 2026-12-04. Source: AGENTS.md@main:352.
- Words: "If there is only one session, and even if it is the saem one as current in an AI, play the select sound.", "when you press enter. just for feedbakc", "esc can continue to be silent"
- Rule: Every pick in the session menu plays the select cue, even of the shown session; Escape there is silent.

### R187 — No sound on Escape from the session menu

- Date: 2026-12-04. Source: src/view.cpp@main:9845.
- Words: "Please no sound when I esc out of the session menu"
- Rule: Escape out of the session menu plays nothing.


## Customization

### R188 — Starlark for UI

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "Starlark for UI. Why."
- Rule: The spec says why the UI's behaviour lives in Starlark.

### R189 — A generic UI library driven from Starlark

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "sounds, UI, behavior on the client. All starlark, driving a generic UI thing exported from C++, where each type of thing is identified, made configurable, unified" / "a little C++ UI library called from starlark, cute and configurable"
- Rule: The client's sounds, UI and behaviour are Starlark driving one small generic C++ UI library, each kind of thing named, configurable and unified.

### R190 — Minimal binary

- Date: 2026-12-02. Source: live.
- Words: "minimal binary, policy in Starlark"
- Rule: The binary stays minimal; policy lives in Starlark.

### R191 — The more minimal the binary

- Date: 2026-12-02. Source: commit 41c44618.
- Words: "The more minimal the binary is on client and server, the more customizable we can be, without having to redeploy it."
- Rule: Values and rules leave C++ for configuration, so a change needs no redeploy.

### R192 — Nexus.app small

- Date: 2026-11-30. Source: docs/policy.md@v1.0.19:500.
- Words: "Ideally we make Nexus.app as small as possible, with everything in starlark and data"
- Rule: Everything that can be is Starlark and data, not compiled in.

### R193 — Everything is data driven

- Date: 2026-11-30. Source: docs/roadmap.sexp@v1.0.19:752; also live, 2026-11-30 (relay).
- Words: "Everything is data driven. Everything is configurable. Config or starlark, or both!"
- Rule: Every look value, timing, sound cue and client behaviour rule is configurable, in config or Starlark.

### R194 — Change the UI dynamically

- Date: 2026-11-30. Source: src/scanner_glow.h@v1.0.19:33; also live, 2026-11-30 (relay).
- Words: "The point of nexus is that you can change the UI dynamically."
- Rule: A UI change is a live policy edit, never a rebuild.

### R195 — Customize by talking, live

- Date: 2026-11-30. Source: docs/ui-configuration.md@v1.0.19:40; also live, 2026-11-30 (relay).
- Words: "We need to be able to customize just by talking to AIs, and this customization goes live right away."
- Rule: A person customizes nexus by asking an AI, and the change is live at once.

### R196 — Prompting rules change live

- Date: 2026-12-02. Source: AGENTS.md@main:183.
- Words: "the whole point is we can change dynamically like this"
- Rule: The prompting rules live in client policy (window.star) so they change live; C++ gives the abilities.
- Note: LOCKED, "Prompts and sending" rule 7.

### R197 — Configuration is talking with your AI

- Date: 2026-12-02. Source: AGENTS.md@main:446.
- Words: "I want to make the way we configure nexus to be TALKING WITH YOUR AI", "using nexus via slash and hotkeys is great", "but we don't configure it that way, TALKING WITH YOUR AI is the UI", "Secrets are handled by talking with you. That's configuration.", "Same with fleet."
- Rule: nexus is configured by talking with an AI; slash commands and keys are for using it, and the help lists only use.

### R198 — Session menu is configuration

- Date: 2026-12-04. Source: AGENTS.md@main:356.
- Words: "all of this ui stuff should be configurable and setup via starlark."
- Rule: The session menu's keys, wrap, corners and cues are configuration, never constants in code.

### R199 — The owner's requests change the defaults

- Date: 2026-11-25. Source: AGENTS.md@main:49.
- Words: "I am changing the settings for users to have when they start with nexus"
- Rule: The owner's requests change vanilla's shipped defaults in the repository, by pull request, never one machine.

### R200 — A refused live edit falls back

- Date: 2026-12-04. Source: AGENTS.md@main:51.
- Words: "yes. if you can't update it, you fall back and try again."
- Rule: A live client edit the window cannot take keeps the last good settings, says why on screen, and is tried again.

### R201 — AGENTS.md is not locked

- Date: 2026-12-02. Source: commit 4753809c.
- Words: "I don't understand why AGENTS.md is locked. seems dumb." / "never asked for that."
- Rule: The owner's rules are not locked text; a change keeps every behaviour he set unless he rules otherwise.

### R202 — UI repeats may wait for v2

- Date: 2026-12-04. Source: AGENTS.md@main:257.
- Words: "I have no problem if we defer the cleanup of UI repeats to v2, as long as we capture them now and put in roadmap."
- Rule: Duplicated modal code may move onto the one card in v2, if recorded in the roadmap now.

### R203 — One program

- Date: 2026-11-30. Source: src/launch_mode.h@v1.0.19:18.
- Words: "The whole point is Nexus is single executable"
- Rule: nexus is one executable; its `ui` word edits the customization layer.

### R204 — MCP is the way

- Date: 2026-11-30. Source: docs/ui-configuration.md@v1.0.19:69.
- Words: "mcp is the way"
- Rule: An AI changes the UI through the server's MCP tool, never by running a program.


## Spec method

### R205 — Write the spec from what is live

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "I would also like us to write a specification for the UI based on how it is working right now. This way we can avoid continual drift."
- Rule: The UI spec describes the window as it works now, to stop drift.

### R206 — Human readable and implementable

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "Make sure the specification is human readable and somebody could implement the nexus UI from it."
- Rule: The spec is readable by a person and complete enough to implement the UI from.

### R207 — Live takes precedence

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "Whatever is live now takes precedence."
- Rule: Where no ruling speaks, the live v1.0.19 behaviour is the target.

### R208 — Newer values take precedence

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "Remember, we have a history of working on this. Newer values take precedence."
- Rule: Where rulings conflict, the newest is the rule; and a newer ruling beats live code.

### R209 — Vanilla only

- Date: 2026-12-05. Source: live, to Rowan.
- Words: "This is meant as a specification for *vanilla* nexus." + "Not as something that must hold, after somebody forks and extends it and customizes it."
- Rule: The spec describes vanilla nexus's shipped defaults; nothing in it binds a fork or a person's customization.

### R217 — The generic selection sound

- Date: 2026-12-05. Source: live, to Rowan's coordinator.
- Words: "can you please make sure when I go "enter" in archive session, it just plays the same "bloop" as tab selection? This is our generic "selection" sound see."
- Rule: The tab's "bloop" is the generic selection sound, `sounds.select` (`sounds.tab` names it). Yes on "Archive session?" plays it once, alone, with no close or accept cue beside it; which cue a modal's yes plays is its declaration's `accept_cue` in Starlark.

## Later rulings, 2026-12-05

### R218 — Paste is a quote

- Date: 2026-12-05. Source: live, to Rowan's coordinator; built in #1039.
- Words: "Can you make it when I cut and paste (even manually, via select drag and drag, and from other sources...) it comes in as a quote? This way double click quote, and cut and paste have the same exact feel"
- Rule: Text pasted or dropped into the prompt goes in as a double-click quote, through the same path; images, files and large pastes are unchanged (`ui_flags.paste_as_quote`, shipped on). Updated 2026-12-05 (PR #1048, `AGENTS.md@main:157`): a single link alone on one line (trimmed of surrounding whitespace, as `chatLinks` finds it) goes in plain at the caret without that whitespace (`ui_flags.paste_link_plain`, shipped on).
- Words (link exception, 2026-12-05): "OK an exception. When I paste a link, it'd by nice if it weren't quoted...."

### R219 — /load is Command-L

- Date: 2026-12-05. Source: live, to Rowan's coordinator; built in #1040.
- Words: "cmd-L and /load are the same!"
- Rule: `/load` opens Load exactly as Command-L does.

### R220 — Refusals are never shown

- Date: 2026-12-05. Source: live, to Rowan's coordinator; built in PR #1041 (6fe38bb3) and PR #1064 (60e22cd6).
- Words: "please don't show me stuff like this" / "this goes to the AI who did the request only."
- Rule: A refused settings or policy change draws nothing in the window. Its reason goes to the log and to the requesting AI's tool answer only; with no requester, to the log only. Supersedes the on-screen notice of #998 (`ui_text.policy_refused` removed).

### R221 — The archive question has no buttons

- Date: 2026-12-05. Source: live, to Rowan's coordinator; built in #1031.
- Words: "there is no "yes" ... nothing in it except "Archive <session name>?" and enter archives, esc cancels ... There is not any YES or NO buttons."
- Rule: The archive modal shows only "Archive <session name>?"; Enter archives, Escape cancels; it has no buttons. Modals support having no buttons.

### R222 — The nexus_ui tool is the way in

- Date: 2026-12-05. Source: merged work, #1034 ("nexus_ui: configure the window by talking with your AI; nexus ui command removed"). Words: none verbatim.
- Rule: An AI customizes the person's window through the `nexus_ui` MCP tool (show, set, unset, undo, history on the person's window layer; `who` required; locked keys refused). The `nexus ui` command is removed.

### R223 — /agents is one table

- Date: 2026-12-05. Source: merged work, #1033 ("/agents: the agents at work, a table by model and effort, on every harness"). Words: none verbatim.
- Rule: `/agents` answers in one bubble holding one table with no heading line: a row per model (most agents first, then by name), Agents centred, a column per effort level present (low to high), and a bold Total row with the total on a light-blue chip.

### R224 — Session choices are the session's own

- Date: 2026-12-05. Source: merged work, #1035 and #1029. Words: none verbatim.
- Rule: `/model`, `/effort` and `/account` affect only their session; every session keeps its own output-window state, bar and bubbles (R216).

### R225 — Grok out of credits

- Date: 2026-12-05. Source: merged work, #1037. Words: none verbatim.
- Rule: Grok's used-up billing shows the same out-of-credits bubble as every harness (the email, the reset time).

### R226 — A person's bubble shows headings as typed

- Date: 2026-12-05. Source: merged work, #1032 ("what you type is what you see"). Words: none verbatim.
- Rule: A person's bubble draws Markdown headings as the prompt showed them (`transcript_style.person_headings`).

### R227 — Command-Up/Down step and wrap

- Date: 2026-12-05. Source: merged work, #1027. Words: none verbatim.
- Rule: Command-Up/Down light one step from the shown session and wrap at the ends; the tick stays on the current session.

### R228 — No hotkey for help

- Date: 2026-12-05. Source: AGENTS.md@main:463-465; PR #1046 (bfdf8ef6).
- Words: "I don't believe the help hotkey works. or at least, I can't get it to work. I don't think we need a hotkey for help anyway so please remove it."
- Rule: No key opens the help sheet (`help_keys` and `_HELP_KEYS` removed in PR #1046); `/help` opens it.

### R229 — No toolkit dialogs: one selection dialog, one modal

- Date: 2026-12-05. Source: live, to Rowan's coordinator; Load built in PR #1045 (e28660c7) and PR #1052 (a2835e28).
- Words: "Are there any other dialogs that look like the yuck load dialog. I want these to stop being created. They are gross." / "They do not match the style of nexus." Of Load: "It should just be a standard selection dialog, like with models, and for the current AI only" / "it should scroll and wrap around" / "enter to load, esc cancel. easy." Also PR #1045: "I dislike the archived sessions load dialog. It's too cluttered."
- Rule: Every list dialog is the model picker's selection dialog (`message_card.visible_rows` 10, `ui_flags.selector_wrap` true, Up/Down move, Enter picks, Escape cancels); every question is the one rounded modal; no toolkit dialog (no title bar, no close box, no buttons) is drawn, and a guard test refuses any other. Load is that selection dialog (`ui_text.load_title` "Load Session"), for the current AI only (three `prKitDialog` modals—account, secret, server—still remain in `v1.0.35`).

### R230 — Command-N opening prompt is unseen and leaves the session clean

- Date: 2026-12-05. Source: AGENTS.md@main:395; PR #1011 / #1040.
- Words: "when a new session starts with cmd-N, I don't want to see this. 'Let's begin' should only go to the AI, not on the screen." / "when I cmd-w on a session, \"Let's begin\" is marking it dirty, and it shouldn't :)"
- Rule: Command-N sends `ui_text.session_new_prompt` ("Let's begin") as an unseen opening turn (`Action.opening`): neither a sending bubble nor a transcript message appears, the session stays `ui_text.session_unnamed` until typed input arrives, and Command-W treats a session holding only notices, the opening prompt, and the AI's reply as clean.

### R231 — First-frame session switch without flash

- Date: 2026-12-05. Source: AGENTS.md@main:391; PR #1047 (49f66cf7).
- Words: "sometimes when I switch to another session tab, I see a little bit of a flash as the session updates. It must not do this. The session should be correct right away when I switch to it, the exception being sometimes the session has to load stuff in first, that's OK"
- Rule: Switching sessions (`FrameHost::switchSession`) applies the window's held session state immediately in the answering frame so transcript, scroll, cursor, knight rider bar, and bubbles never flash empty or hollow lost while awaiting the server's next tick.

### R232 — Session menu Enter and Escape with Command held

- Date: 2026-12-05. Source: AGENTS.md@main:381; PR #1049 (476f736f).
- Words: "Can you please fix it so that even if i am still holding cmd, enter will select the session from the menu. same for esc"
- Rule: With the session menu open, Command-Enter picks the lit session (like Enter) and Command-Escape closes the menu (like Escape), taking precedence over prompt/stop shortcuts while the menu shows.

### R233 — Knight rider bar clears text, bubbles, and notifications

- Date: 2026-12-05. Source: PR #1055 (bc872fa4); `src/view.cpp:5493-5792`.
- Words: "Nothing should go under or over it, for AI text, bubbles or notifications"
- Rule: Pending replies, notices, compacting bubbles, and credit banners declared after the transcript (`afterTranscript`) begin on their own clear row below the knight rider bar so nothing renders under or over the scanner.

### R234 — Prompt history remembers submitted slash commands

- Date: 2026-12-05. Source: PR #1056 (bd98d2eb); `src/view.cpp:5953-5957`. Words: none verbatim.
- Rule: Prompt history (`Up`/`Down` on an empty prompt) recalls submitted slash commands (`PromptCommands`) alongside ordinary prompts.

### R235 — /update server command refreshes harnesses

- Date: 2026-12-06. Source: PR #1061 (d79f5ccb) & PR #1062 (f13c0564); `policy/rules/server/conversation.star:188-191`. Words: none verbatim.
- Rule: `/update` (with no arguments) triggers a server-side `update_harness` refresh across connected harnesses and pairs with daily catalog expiry.

### R236 — Command-Enter with queued turns takes the queue

- Date: 2026-12-06. Source: PR #1063 (e347466c); `policy/rules/client/window.star:1313-1339`. Words: none verbatim.
- Rule: With an empty prompt, nothing held, and `queued > 0`, `Command-Enter` plays the nudge and sends `take_queue` (refining R055); `full_send` wakes on `held or queued > 0`.

### R237 — Quote inline reply images and copy images with surrounding transcript text

- Date: 2026-12-06 (settled 2026-12-10). Source: GitHub Issue #1098, v1 PR #1298 (`89992205`) (related: #1075, #1076). Words: none verbatim (synthesized from #1098 and v1 PR #1298).
- Rule: In v2, match v1 PR #1298 (`89992205`) across one `paragraph, image, paragraph` unit fixture plus a macOS nightly real paste round-trip: (1) **Quote**: double-click (or double tap on touch) attaches the image's original server-read bytes to the draft like a paste (never a `> ` text line); draft text and clipboard are untouched, prompt takes focus, transcript does not move; (2) **Copy Image**: one-row right-press menu at the pointer styled like the session menu (click, press slid onto it, or `Enter` copies; `Escape`, press elsewhere, or scroll closes; takes keys on press only; v2 model ports v1's `models/ImageMenu.tla`), plus touch `1000 ms` long press (`ui_style.image_long_press_ms`; moving past slop or lifting early does nothing new); always copies original server-read bytes (never display copy, across machines via `A10` `sync.blob`, full-size pixels added from a background thread), playing `sounds.select` (tab bloop) exactly once per image copy (never `sounds.copy`) and one smooth in-frame white flash (`ui_colors.image_copy_flash`, peak `0.25` `ui_style.image_copy_flash_opacity`, `150 ms` `ui_style.image_copy_flash_ms`); (3) **Mixed selection**: image taken whole and tinted, `Command-C` keeps `sounds.copy`, writes HTML in reading order plus plain text `[Image: alt (path)]` (`ui_text.image_clip_text`). Config keys: `ui_flags` (`image_quote`, `image_copy`, `image_copy_rich`), `ui_style` (`image_long_press_ms`, `image_copy_flash_ms`, `image_copy_flash_opacity`), `ui_colors.image_copy_flash`, `ui_text` (`image_copy`, `image_clip_text`, `image_copy_failed`). Known platform gaps: Linux has no image clipboard flavour (HTML and text only), Android has no clipboard, iOS cannot attach files yet.

### R238 — Compact top tab bar height and pill height

- Date: 2026-12-06. Source: PR #1101 (`emma/v1-dash-outline`); `policy/rules/config.json`.
- Words: "Let's try making this more compact vertically. Especially the space above and below the tab names." -> tuned live with `nexus_ui` (`tab_style.height = 52`, `tab_style.tab_height = 42`): "Perrfection."
- Rule: Ship `tab_style.height = 52` (down from `80.8`) and `tab_style.tab_height = 42` (down from the built-in `45.5` fallback), leaving `5 pt` top and bottom margin around each `42 pt` pill in the `52 pt` strip.

### R239 — Retain pulsing blue cursor while waiting on pending operations

- Date: 2026-12-06. Source: Stella live repro (primary-session cursor turned grey while her Inky benchmark and queued retry were pending); `docs/ui-spec/06-knight-rider-bar.md`, `app/sync/session_cursor.{h,cpp}`, `app/sync/models/AppSyncCursor.tla`.
- Words: "Please update the spec so we retain the behavior of blue cursor while AI is waiting on something to complete." / "Please make sure v1 and v2 conform to spec for cursor grey vs. blue."
- Rule: `CursorState::Idle` (`CursorLook::Grey`) strictly means the AI has stopped and is waiting on nothing. Unless broken (`Red`), out of credits at rest (`None`), or link-lost (`Outline`), a session MUST remain `Busy`/`Working` (`CursorLook::Pulse`, never falling back to `Grey`, including across restarts/swaps) whenever any of the following holds: (1) an open turn (`openTurn != 0`), starting/runnable-recovery driver, busy harness, or `childAgents > 0`; (2) queued prompts, continuations, or deliverable wakeable bus messages; (3) a scheduled self-wake (`every == 0`) or active `wakeRetry` targeting the session (`wakeSession(ai, w.session) == id`), eagerly loaded from durable notes at startup before any new tool call; (4) an unreleased `nexus_own` declaration (`Ownership`) targeting the session (`wakeSession(ai, own.session) == id`), updating immediately on `declare`/`release` and surviving restarts; (5) a running/uncollected `nexus_ssh` background job started by the session or an active `/goal` continuation loop (`info.goal` non-empty).

### R240 — Centered secrets pill, paste-then-Enter save, no confirmation dialog, focus to prompt

- Date: 2026-12-06. Source: live / PR #1108 (`2a302bb5`; `app/window/secret_dialog.{h,cpp}`, `app/window/widget_renderer.{h,cpp}`, `app/window/window_shell.{h,cpp}`).
- Rule: In the secrets AskCard (`AskPill`), masked text (`••••••••`) is horizontally centered (`TextAlign::Center`). Pasting populates the centered masked field without auto-closing; pressing `Enter` saves. On save success, the dialog closes immediately with NO follow-up confirmation dialog (`show_confirmation_message` always false; no `VaultPage::Message` / `"Stored..."` screen) and returns keyboard focus directly to the active chat prompt (`Composer`). On save failure, the dialog stays open with an error message (scrubbing any echoed secret bytes) so the user can retry.

### R241 — `nexus_secrets(action="set", name=...)` live masked vault dialog in calling AI's tab

- Date: 2026-12-06. Source: live / PR #1108 (`2a302bb5`; `SecretDialogController::open_ai_vault_prompt`, `WindowShell::open_ai_vault_prompt`).
- Rule: Calling `nexus_secrets(action="set", name=...)` opens the live masked AskCard vault dialog (with R240 behavior) in the calling AI's tab bound to `vault/<ai>/<account>` (prefilled key name). Raw secret bytes never pass through the AI or appear in transcripts, draw text, errors, diagnostics, or logs; the tool returns only `stored` or `cancelled`/`refused`.

### R242 — `nexus_session_open(name, brief)` background visible secondary session

Superseded by R267 (v1.0.52): the tool is retired and only the person creates sessions.

- Date: 2026-12-06. Source: live / PR #1108 (`2a302bb5`; `TabStrip::open_ai_named_session`, `WindowShell::open_ai_named_session`, `WindowShell::on_ai_turn_finished`).
- Rule: `nexus_session_open(name, brief)` opens a visible secondary session in the AI tab group with a normalized short lowercase name (e.g. `"hydrogen pro"`, trimmed and ASCII-lowercased, `<= 64` printable characters) without stealing focus or switching the active tab/session (or altering phone view), starts its turn on `brief`, and never auto-closes when its turn finishes.

### R243 — Slash commands seal visible streaming text before rendering below it

- Date: 2026-12-06. Source: live.
- Rule: Slash commands (`/model`, `/usage`, `/info`, `/agents`, etc.) executed while streaming `growing` text is already visible on screen must seal/commit the visible `growing` text first so command output/notices always render **below** text already shown, never above or interleaved out of order.

### R244 — Antigravity `/usage` reports real Cloud Code / G1 quota and live `SessionMeter`

- Date: 2026-12-06. Source: live / `app/drivers/meter.{h,cpp}` (`SessionMeter`).
- Rule: Antigravity `/usage` reports real Cloud Code / G1 quota windows (where available) together with live `SessionMeter` context usage (`context used/window (pct%)`) and token counts (`tokens in (cached), out`) instead of `"Antigravity does not report usage"`.

### R245 — Knight Rider bar restricted from full-width wrap with grey overflow pill

- Date: 2026-12-06. Source: live / `docs/ui-spec/06-knight-rider-bar.md`, `scripts/views/ui_dsl.star`, `scripts/sprint/dashboard.star`.
- Rule: Restrict the Knight Rider bar from wrapping or spanning the full row width, restoring the little grey overflow number popup/pill (`+N`) to the right of the lamps whenever active agent cells are clipped to fit (refining R092 and R093).
- Note: Initial `1/2` (`50%`) cap widened on 2026-12-06 by **R246** to `2/3` (`66.666667%`) matching AI reply text.

### R246 — Knight Rider bar widened to 2/3 row width matching AI reply text

- Date: 2026-12-06. Source: live (`policy/rules/config.json`, `src/view.cpp`, `docs/ui-spec/05-prompt-entry.md`, `docs/ui-spec/06-knight-rider-bar.md`).
- Words: "Please increase the knight rider bar to the 2/3rds matching AI text" / "Please update the specification to match."
- Rule: `ui_style.scanner_share_percent` is `66.666667` (`2/3`, matching AI reply width `reply_width` / `bubble_max_percent`). Whenever active agent pips exceed what fits inside that `2/3` cap (reserving room for the badge), lamps are clipped so the lamps plus badge stay within `2/3` and the clipped `+N` count renders in a grey `CaptionBubble` pill to the right. While the strip fits alongside right-aligned person bubbles (`<= 100 - person_bubble_max_percent`, `50%` on desktop), they share the pinned row; once the strip widens past `50%` (into `50%..66.67%`), trailing/pending person bubbles take the line above so nothing ever overlaps (refining R076 and R245).

### R247 — Immediate Out-of-Credits clearance on live turn progress

- Date: 2026-12-06. Source: live repro on `Emma` tab (`src/server/supervisor.cpp`, `models/OutOfCredits.tla`, `tests/server/credits_walk.cpp`, `drivers/rpc/nexus_rpc/backends.py`).
- Words: "It still says you are out of credits. Is this a bug?"
- Rule: `"Out of credits"` (`shown.out`) clears and the pulsing blue Knight Rider bar returns immediately on real non-errored turn progress (`Text`, `Tool`, or `ChildAgents`), not solely on `Done(Ok)`, so turns held open by background subagents clear the red status bubble and restore the working cursor as soon as credits work again (refining R102, R103, and R156).

### R248 — Suppress prompt caret and selection highlight while any tab menu or modal popup is open

- Date: 2026-12-06. Source: live (`v1.0.38`, `src/view.cpp`, `tests/window/test_popups.cpp`, `app/window/`, `scripts/views/`).
- Rule: Whenever any tab session menu, touch account menu, compact phone menu, picker, dialog, or modal popup is open on the active tab, the prompt is inactive: zero caret and zero selection highlight are drawn in the prompt window, and no prompt edit/history/submit keys fire. Dismissing the menu or popup on the same tab restores keyboard focus, caret, and prior selection cleanly without losing the draft.

### R249 — Silent empty-output ACP turns on wake/peer/post-tool and dropping standalone whitespace-only AI replies

- Date: 2026-12-06. Source: live (`v1.0.38`, `drivers/rpc/nexus_rpc/backends.py`, `driver.py`, `src/server/supervisor.cpp`, `app/drivers/`, `app/broker/`).
- Rule: On Antigravity, an ACP `"model output must contain either output text or tool calls"` refusal is translated to a clean `"ok"` completion (preserving reported usage) when the turn opened for a wake or peer bus message (with no human steer) or has already executed a tool call, remaining a `harness` error only on a direct human prompt that produced neither tool calls nor text. When sealing a standalone, non-continued AI reply block (`!cut && !continuing`) whose gathered bytes are solely ASCII whitespace (`' '`, `'\t'`, `'\n'`, `'\r'`), drop that empty block without emitting a transcript reply while preserving whitespace verbatim on cut or continuing streaming chunks.

### R250 — Antigravity back-to-back steer FIFO serialization without mid-flight prompt preemption

- Date: 2026-12-06. Source: live Glenn repro (`v1.0.38`, `drivers/rpc/nexus_rpc/driver.py`, `backends.py`, `models/TurnStop.tla`, `app/drivers/`).
- Words: "Yes please do this now."
- Rule: On Antigravity (`QUEUES`), sending a concurrent `session/prompt` while an earlier `session/prompt` (either the turn's initial prompt `P0` or an earlier steer `S1`) is actively generating its foreground model/tool turn cancels the in-flight prompt, runs the later steer out of order, and strands or drops the earlier message. The driver tracks foreground model/tool generation vs idle background-subagent wait and serializes steer `session/prompt` calls strictly FIFO one at a time—never sending the next `session/prompt` until the currently open prompt has either returned `{}` or finished its foreground step and parked waiting on background sub-agents.

### R251 — Antigravity sub-agent conversationId tracking across kill, list, and send_message

- Date: 2026-12-06. Source: live (`v1.0.39` `c78cd691`, `drivers/rpc/nexus_rpc/backends.py`, `models/RpcChildAgents.tla`, `app/drivers/adapters.cpp`, `app/drivers/models/AppDrivers.tla`).
- Rule: `AntigravityAgents` binds each completed `invoke_subagent` call's returned `conversationId` (falling back to `toolCallId` when absent) to `rawInput.Role` (never `Prompt`), removes killed `conversationIds` on `manage_subagents(Action="kill", ConversationIds=[...])` (in addition to clearing all on `Action="kill_all"`), reconciles live active vs idle sub-agents on `manage_subagents(Action="list")`, and re-activates idle workers on completed `send_message(Recipient=...)` so killed 1-card sub-agents never accumulate on the Knight Rider strip.

### R252 — Hold Antigravity steers during parent tool calls, isolate subagent MCP preempt, and attach steered images

- Date: 2026-12-06. Source: `v1.0.39` (`24b480cb`, `drivers/rpc/nexus_rpc/driver.py`, `backends.py`, `models/TurnStop.tla`, `models/witnesses/WTurnSteerDuringTool.cfg`).
- Rule: On `QUEUES` harnesses (Antigravity ACP), steers queued while an active parent tool call (`toolCallId` without `':'`, guarded by `PARENT_TOOL_HOLD_MAX_SECONDS = 120.0` s) is running are held in the driver and flushed once parent tools finish or assistant text streams, preventing off-by-one invisible queuing behind a tool loop (`NoSteerDuringQueueTool`). Sub-agent MCP calls (`<subagentId>:<callId>`) are tracked separately (`subagent_mcp_tools`) so live person steers do not preempt a sub-agent MCP wait when no parent tool is active (`_only_subagent_mcp_active`). Pasted images inside steered messages resolve and attach via `with_images(..., prompt=said)` on Codex `turn/steer`, Antigravity ACP `session/prompt`, and Muse `turn/steer` identically to initial prompts.

### R253 — Enable Antigravity AI overage credits in ACP mode and clear Out verdicts

- Date: 2026-12-06. Source: `v1.0.41` (`63e052dd`, `drivers/rpc/nexus_rpc/antigravity_account.py`, `src/sync/hub.cpp`, `tests/sync/credit_checks_test.cpp`).
- Rule: Before launching `agy acp`, seed `userSettings.useAiCredits = true` in `<home>/.gemini/config/config.json` (preserving plugins and user settings, healing malformed files, tightening `.gemini/config` to `0700`) so the `agy 1.5.25` ACP language server attaches `GOOGLE_ONE_AI` to CodeAssist requests. `use_g1_credits_enabled()` honors both `config/config.json` (`userSettings.useAiCredits`) and `antigravity-cli/settings.json` (`useG1Credits`); `_has_available_credits()` enforces `minimumCreditAmountForUsage` / `minimumUsableCreditAmount` against dust balances; and `Hub::usageLooked` returns `CreditVerdict::Available` for `antigravity` alongside `codex` when `beyond == true` even with 5h buckets at 100%, clearing stale `"Out of credits"` bubbles.

### R254 — Show AI prose in peer turns by default in Command-H hide mode

- Date: 2026-12-06. Source: `v1.0.42` (`8e89e925`, `policy/rules/config.json`, `src/window_app.h`, `src/peer_talk.h`, `src/sync/hub.cpp`, `src/sync/sessions.h`, `drivers/rpc/nexus_rpc/tools.json`, `docs/peer-talk.md`, `app/window/transcript.{h,cpp}`, `scripts/views/`).
- Rule: Stock `transcript_style.hide_mode.peer_talk` is `"show"` (was `"fold"` in v1.0.35), so Command-H hide mode keeps white AI prose (completed and growing) visible in turns opened by another AI's bus message while still hiding incoming bus messages and tool calls (`hide_mode.kinds = ["tool", "bus"]`). Setting `peer_talk` explicitly to `"fold"` preserves full folding except an ending question. Refines **R099**.

### R255 — Emit `text-end` at Grok and Antigravity ACP step boundaries

- Date: 2026-12-06. Source: `v1.0.42` (`7d701c36`, `drivers/rpc/nexus_rpc/backends.py`, `driver.py`, `drivers/rpc/test_driver.py`).
- Rule: Close open assistant text blocks cleanly via `end_step()` (`release` + `turn.end()`) on Grok `response_completed` / `turn_completed` / `tool_call_delta_chunk` and Antigravity parent ACP `tool_call` / `tool_call_update` / `agent_thought_chunk` / `plan` / `user_message_chunk` / `steered_end` boundaries so consecutive model steps never concatenate across a period without whitespace, while keeping Antigravity sub-agent tool calls (`<subagentId>:<callId>`) from splitting mid-sentence parent streaming and re-arming `quota_notice` prefix buffering on each new Antigravity step.

### R256 — Pin Muse `subagent_spawn` default to `muse-spark-1.3` at `medium` effort

- Date: 2026-12-06. Source: `v1.0.42` (`d52bf581`, `drivers/rpc/nexus_rpc/muse_account.py`, `drivers/rpc/test_muse_account.py`, `drivers/rpc/test_harness_tools.py`).
- Rule: When project tools are served, stage `.agents/agents/{general-purpose,spark,wonder}.md` in Muse's private `--trust-workspace` room (`O_NOFOLLOW` owner-only `0o700` dirs and atomic `0o600` writes; removed when chat-only without served tools) so `general-purpose` and `spark` `subagent_spawn` calls default to `muse-spark-1.3` at `medium` effort and `wonder` runs `muse-wonder-1.0` at `high` effort without altering the parent session's model or effort.

### R257 — Frame-1 blue working cursor on prompt from Out of credits and sibling session recovery

- Date: 2026-12-07. Source: `v1.0.43` (`7bbd9d29`, `src/cursor.{h,cpp}`, `src/frame_host.cpp`, `src/view.cpp`, `src/sync/client.{h,cpp}`, `src/sync/hub.{h,cpp}`, `src/server/credits.h`, `src/server/supervisor.{h,cpp}`, `src/server/drivers.{h,cpp}`, `src/server/server.cpp`, `models/OutOfCredits.tla`, `models/witnesses/WCreditsTrying.tla`, `tests/window/test_frame_host.cpp`).
- Rule: Retire `CursorState::CreditsCheck`. When an out-of-credits session is at rest (`Idle`), the window draws no cursor (`CursorState::None`) and shows the `"Out of credits"` bubble (`sync::showsOutOfCredits`). As soon as the person sends a prompt (`view->outgoing` -> Frame 1 `Busy`, ahead of any server round trip) or a turn tries to run (`Busy` / `Working`), `sync::withCredits` preserves `Busy`/`Working` (`CursorLook::Pulse`, pulsing the blue working strip immediately) and `sync::showsOutOfCredits` + `Hub::refresh` hide the `"Out of credits"` bubble (`TryingIsBlue`) while keeping `Hub::rawCredits` friend presence and ethical holds (`Supervisor::creditsHeld`, `HoldOutlivesRestart`, and stated `waitUntil_`) intact; if the turn hits the usage limit again, the `"Out of credits"` bubble returns immediately at rest (`None`). Whenever any session on an account answers without error (`out.answeredOn`) or a subscription usage lookup reports `CreditVerdict::Available`, `Credits::available`, `Supervisor::creditsAvailable`, `Drivers::accountCreditsAvailable`, and `Hub::clearAccountCredits` immediately clear `"Out of credits"` bubbles, `creditsHold_`, and `<dir>/credits` (`CreditsBook`) across every sibling session sharing that account and deliver held wakes/continuations (`NeverOutWithCredits`). Refines **R102**, **R103**, and **R247**.

### R258 — Stable adjacent AI reply spacing and cross-mode heights across `Command-H` (`0.00 px` shuffle)

- Date: 2026-12-07. Source: `v1.0.43` (`bf4c8464`, `src/view.{h,cpp}`, `docs/policy.md`, `tests/window/test_input.cpp`, `app/window/`, `scripts/views/`).
- Rule: Space adjacent visible `EntryKind::AI` items (and a live growing AI reply after a visible AI item) by a paragraph gap (`Part::ContinuedReply`, `kItemContinuesReply`, `ui_style.line_pitch`) whenever nothing shown stands between them in **both** hide mode on and off—whether directly adjacent or separated only by tools hidden in both modes by `hidden_tool_prefixes` / `!show_tools`—rather than gating `continues`/`continued` on `hideMode`. Backfill unmeasured single-entry non-tool item heights in `itemsOf()` from heights measured later in the other mode (adjusting for `kItemContinuesReply` gap differences when width matches within `1 px`) and clear `view.hiddenItems` alongside `view.items` on live `transcriptStyle` changes so toggling `Command-H` at the foot (with or without growing text) or scrolled up when no visible entry changes produces exact `0.00 px` vertical and horizontal movement (`hideModeDoesNotShuffleWhenNothingVisibleChanges`).

### R259 — Settle unfinished Muse sub-agents before `session/resume` (`re-f1cfac82`)

- Date: 2026-12-07. Source: `v1.0.43` (`b5fd88ea`, `drivers/rpc/nexus_rpc/muse_account.py`, `backends.py`, `driver.py`, `drivers/rpc/test_muse_account.py`, `docs/rough-edges-fixed.txt`).
- Rule: Before spawning `muse serve` on a resumed Muse session (`self.harness == "muse" and self.resume`), `muse_account.settle_session_subagents(home, session_id)` traverses `<home>/.local/share/muse/sessions/<YYYY>/<MM>/<DD>/<session_id>` with `O_NOFOLLOW` and owner-UID verification, acquires a non-blocking `flock(LOCK_EX | LOCK_NB)` writer lease on `.session.lock`, sequentially folds each durable child's status in `session.jsonl`, and appends + `fsync`s `subagent.control.status_updated` (`"control_status": "closed"`) for any child not yet `resultReady` or `closed`, preventing crashed `recoveryPending` children whose `owner_state` is already `"closed"` from permanently leaking Muse root execution-pool slots (`agents.execution_capacity = 64`).

### R260 — Raise stock `max_subagents` to `1024`, clamp Muse at `64`, verify `scannerFit` at `100` / `1025`

- Date: 2026-12-07. Source: `v1.0.44` (`d25197c2`, `src/accounts/registry.{h,cpp}`, `src/sync/friend_notes.h`, `src/server/home.{h,cpp}`, `drivers/claude/src/subagents.ts`, `drivers/rpc/nexus_rpc/subagent_limit.py`, `tests/window/scanner_glow_test.cpp`).
- Rule: Raise the default per-session sub-agent limit (`accounts::kDefaultMaxSubagents`, `FriendStatus::maxSubagents`, `nexus_rpc.subagent_limit.DEFAULT`, and Claude driver `kDefaultMaxSubagents`) from `32` to `1024` while keeping `ais.json` top-level and per-AI `max_subagents` overrides in `[1, 1024]`. Clamp Muse's `-c agents.execution_capacity` to `min(limit + 1, 64)` (`MUSE_MOST_CAPACITY = 64` = 63 concurrent sub-agents + 1 root slot) in `nexus_rpc.subagent_limit.apply` and `muse_capacity` so values above `63` (including `1024`) satisfy Muse 1.4.25's 64-slot startup limit and report `64` truthfully in spawn slots / `nexus_health`. Verify `nexus::scannerFit` at `100` and `1025` (`1024` sub-agents + `1` root turn), yielding `63` clipped lamps + `+N` badge within the `2/3` (`66.666667%`) row width cap.

### R261 — Separate passive session waits (`Hub::setWaiting`) from active turns when out of credits

- Date: 2026-12-07. Source: `v1.0.44` (`453d6804`, `src/sync/hub.{h,cpp}`, `src/server/supervisor.cpp`, `src/server/drivers.cpp`).
- Rule: Track passive session waits (`Hub::setWaiting` for one-shot self-wakes, unreleased `nexus_own` ownership, and file/`nexus_ssh` jobs) separately from active supervisor turns and child agents (`supActivity`). `Hub::refresh` suppresses the `"Out of credits"` bubble (`TryingIsBlue`) only while an active turn or child agent runs (`supActivity == Activity::Busy || supActivity == Activity::Working`), promoting `Idle -> Working` for `waiting_` only when `!view.credits.out`. Passive waits therefore return cleanly to `Idle` (`CursorState::None`) and the `"Out of credits"` bubble as soon as a usage limit or out-of-credits state is hit, without blocking `/account` switch credit lookups, opening spurious `CreditChecks` turns, or marking peers working while out; `Supervisor::activity` guards `heldWake_`/`limitWake_` with `!credits_.out()`, and `Hub::setActivity` normalizes `Idle` agent counts to `0` so repeated `Idle` updates preserve `activity_.end()`.

### R262 — Report Antigravity & Muse `/agents` models/efforts and raise `kMaxChildLabels` to `1024`

- Date: 2026-12-07. Source: `v1.0.44` (`78d29433`, `drivers/rpc/nexus_rpc/{backends.py,catalog.py,driver.py,muse_account.py,refresh_catalog.py}`, `drivers/claude/src/driver.ts`, `src/driver/protocol.h`, `src/sync/hub.{h,cpp}`).
- Rule: Raise child `(label, model, effort)` wire capacity (`kMaxChildLabels` / `MAX_CHILD_LABELS`) from `64` to `1024`. Implement `AntigravityAgents.runs()` resolving each spawned child's `(model, effort)` from `invoke_subagent` `Model`/`TypeName` (`browser` -> `flash`, others -> `inherit`) against effective session/catalog `default_efforts` (persisted from ACP `currentValue` and Muse `defaultReasoningEffort`), confirming from `<brain>/<cid>/.system_generated/logs/transcript.jsonl` (`O_NOFOLLOW`) once step 1 records `"model"` and preserving across `send_message` and `manage_subagents`. Implement `MuseAgents.runs()` from `modelId`/`reasoningEffort`, `SUBAGENT_ROLES`, catalog `defaultReasoningEffort`, or parent session `(model, effort)`. In `Hub::applyMessage` (`/agents`), resolve unset/`"default"`/`"selected"`/family-prefix session models and efforts via `aiInfo` and catalog `order`/`default_efforts`, and track true `childCounts_[id]` in `Hub::setChildren` so overflow children past `1024` render on `—` instead of becoming parent rows.

### R263 — Carry `CreditsBook` across swap `adopt` and `/clear`, and keep parked/default child models

- Date: 2026-12-07. Source: `v1.0.44` (`3255fe7d` & `453d6804`, `src/server/drivers.cpp`, `src/server/supervisor.cpp`, `drivers/rpc/nexus_rpc/{backends.py,driver.py}`).
- Rule: Load and apply `<dir>/credits` (`CreditsBook`) in `Drivers::startSession` (covering `/clear` cold starts) and `Drivers::adopt` + `Supervisor::adopt` (covering hot-swaps where an idle session's snapshot did not carry out-of-credits or only another sibling session / hub usage check recorded the account's book entry). On Antigravity turn end (`Turn` finish), call `AntigravityAgents.park()` when present instead of discarding the tracker so `running`/`invoked`/`managing`/`messaged` clear for parked hosts while live idle sub-agents keep their `(Role, model, effort)` for later `send_message` / `manage_subagents` calls; on Muse (`muse_prompt`), fall back to `turn.agents.parent_model` when `turn.session_model` and `turn.model` are unset.

### R264 — Antigravity's low AI credit balance sentence is the account bubble

- Date: 2026-12-07. Source: `v1.0.46` (PR #1130, `c54443d1`, `a7842d5d`, `drivers/rpc/nexus_rpc/backends.py` `QUOTA_PHRASES`/`QUOTA_NOTICES`, `tests/driver/quota_cases.json`).
- Rule: "Your AI credits balance is too low to continue." from Antigravity, alone or after ordinary reply text, with an optional "Resets in ..." tail, is account exhaustion: it goes through the usage-limit event and reset lookup to the shared red "Out of credits" bubble, the reply text before it is kept, and a sentence split across stream chunks is buffered at that boundary rather than shown.

### R265 — Person corrections keep their order across turn boundaries

- Date: 2026-12-07. Source: `v1.0.47` (PR #1131, `754a0274`, `2cec4c79`, `50e97a04`, `3607f58b`, `7db30dd9`; `docs/driver-protocol.md` rule 5, `src/server/supervisor.cpp`, `drivers/rpc/nexus_rpc/{driver,backends}.py`, `models/TurnStop.tla`, `models/TakeQueue.tla`). Related open request: PR #1128 (`t-fa-person-latest`).
- Rule: Reply text that arrives while the person's newer message is not yet confirmed taken is preceded by one server notice ("This reply arrived while your latest message was still awaiting confirmation.", or "Reply from background work that began before your message." for text a driver marks `beforePrompt`), the provider's words left whole; at a successful natural turn boundary a steering harness gets every queued person message together, in send order, within the size and native-goal boundaries; the RPC drivers wait for a steer's acceptance before offering the next, and a refused steer and those behind it wait in order for the next turn; Muse drains an unrelated background turn and opens the person's input before forwarding corrections; a delayed reply stays in its own session after a tab switch and through the store to a reconnected client.

### R266 — Trim clipboard padding from API keys only

- Date: 2026-12-07. Source: `v1.0.48` (PR #1132, `e102779c`, `7ca63f08`, `src/frame_host.cpp`, `tests/window/test_frames.cpp`).
- Rule: Saving a vault value whose name is `API_KEY` or ends in `_API_KEY` trims leading and trailing ASCII whitespace; every other name, passphrases included, keeps its bytes exactly.

### R267 — Only the person creates sessions

- Date: 2026-12-07. Source: `v1.0.52` (PR #1136, `27dbf9ef`, `a5fdaf04`, `AGENTS.md@v1.0.52`, `docs/driver-protocol.md`); AGENTS.md rule text (the owner's recorded decision). Supersedes R242.
- Rule: Only the person creates new tab sessions, with Command-N for the selected AI; no AI driver offers an MCP tool or driver-protocol command that opens a sibling session, and the server treats the retired `session-open` driver message as an unknown kind and skips it.

### R268 — `/merge` and `/close all` stop busy sessions immediately and never wait

- Date: 2026-12-10. Source: v1 PR #1293 (`74e09c8b`).
- Words: "when the user says do it, we do it"; "Make `/close all` do the same thing as `/close`."
- Rule: Neither `/merge` nor `/close all` waits on or refuses a busy session: both stop any busy session immediately and proceed. A `/merge` durably records its `dropped` and `stopped` lists in the store so they survive a server restart.
