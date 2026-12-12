load("client/accounts.star", account_window = "describe")
"""The window application. The platform draws the panels and captures the declared keys."""

# Curves are [fraction of cycle, level] pairs. The native renderer moves between them as the curve's *_motion says.
def _clock(state, config):
    clock = state.get("ui", {}).get("clock")
    settings = config.get("clock", {})
    if not clock or not settings.get("visible", True):
        return ""
    weekdays = settings.get("weekdays", ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"])
    months = settings.get("months", ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"])
    hour = clock["hour"]
    values = {
        "weekday": weekdays[clock["weekday"]], "day": str(clock["day"]),
        "month": months[clock["month"] - 1], "year": str(clock["year"]),
        "hour12": str(hour % 12 or 12), "hour24": ("0" if hour < 10 else "") + str(hour),
        "minute": ("0" if clock["minute"] < 10 else "") + str(clock["minute"]),
        "second": ("0" if clock["second"] < 10 else "") + str(clock["second"]),
        "ampm": settings.get("am", "AM") if hour < 12 else settings.get("pm", "PM"),
    }
    text = settings.get("format", "{weekday} {day} {month} {hour12}:{minute} {ampm}")
    for key, value in values.items():
        text = text.replace("{" + key + "}", value)
    return text

def _prompt_style(config):
    style = dict(config.get("prompt_style", {}))
    if "caret_curve" not in style:
        seconds = style.get("caret_seconds", 1.5)
        top = min(style.get("caret_hold", 0.1) / seconds, 0.45)
        bottom = min(style.get("caret_bottom_hold", style.get("caret_hold", 0.1)) / seconds, 0.45)
        rise = (1.0 - top - bottom) / (1.0 + style.get("caret_fall_ratio", 0.5))
        points = [[0, 0], [rise, 1]]
        if top > 0:
            points.append([rise + top, 1])
        if bottom > 0:
            points.append([1.0 - bottom, 0])
        style["caret_curve"] = points + [[1, 0]]
    # How the caret moves between the curve's keyframes: "ease" (slows to a stop at each) or "linear" (constant speed).
    if "caret_motion" not in style:
        style["caret_motion"] = "ease"
    return style

def _transcript_style(config):
    style = dict(config.get("transcript_style", {}))
    if "scanner_curve" not in style:
        style["scanner_curve"] = [[0, 0], [0.5, 1], [1, 0]]
    # How the scanner's head moves between the curve's keyframes: "ease" (slows into each end) or "linear" (constant
    # speed, an instant bounce). Glenn, 2026-11-30, of linear: "the constant time looks terrible. Please go back to ease-in".
    if "scanner_motion" not in style:
        style["scanner_motion"] = "ease"
    # Line length of an AI reply, in characters, shared by paragraphs and bullets. Unset means 160: long enough that on a
    # desktop two thirds of the conversation (reply_width) binds first, up to a 6K display's full screen (Glenn, 2026-12-02:
    # "It seems you have set the AI to have a 50% width limit on text, but it's supposed to be 2/3rds").
    if "reply_measure" not in style:
        style["reply_measure"] = 160
    return style

# What each slash command does, one idea a row, as /help shows it (_help_sheet): the forms typed (each drawn as a key),
# the command they belong to (a _COMMANDS name, which places the row in its help group), and a short plain line, verb
# first. Glenn, 2026-12-01: "Make it very clear and easy to read and scan"; 2026-12-02: "Please simplify text.
# \"Choose the model\" -> \"Choose model\"" and "\"Switch to that model\" -> \"Switch model\"": verb and object, no
# articles or pointer words, the same for the key rows below. A fork adds or rewords a row with command_help in its
# config ({"<form>": "<what it does>"}).
_COMMAND_HELP = [
    (["/clear"], "/clear", "Clear conversation"),
    (["/compact"], "/compact", "Compact conversation"),
    # Every session of this AI made one (Glenn, 2026-12-08: "just want to merge them all"; docs/merge.md).
    (["/merge"], "/merge", "Merge sessions"),
    (["/goal <text>"], "/goal", "Set goal"),   # Glenn, 2026-12-02: "Remove (repeated every 5m)"
    (["/goal"], "/goal", "Show goal"),
    (["/goal clear"], "/goal", "Clear goal"),
    # One row: /name alone, which shows the name, and /name clear work when typed and are in docs/policy.md's command
    # table (two rows left the Conversation column more than two rows taller than the others: help_overlay_unit
    # popupOverADimmedWindow).
    (["/name <words>"], "/name", "Name session"),
    (["/stop"], "/stop", "Stop AI"),
    # Command-L typed (Glenn, 2026-12-05: "/load is a nexus feature", "cmd-L and /load are the same!").
    (["/load"], "/load", "Load session"),
    # Command-N and Command-T typed (Glenn, 2026-12-08: "can you please add /new and /terminal as commands in any AI
    # prompt, they simply create a new session in the current AI tab and a terminal tab respectively. /new can take the
    # name as an argument (optionally)."). The name is optional; /new alone makes a session as Command-N does.
    (["/new <name>"], "/new", "New session"),
    (["/terminal"], "/terminal", "New terminal"),
    # The effort is optional (/model fable works); shown because it is the common path (Glenn, 2026-12-02: "make sure
    # to document /model <model> <effort>", "since that will be common path", "for example: /model fable high").
    (["/model <model> <effort>"], "/model", "Switch model"),
    (["/effort <level>"], "/effort", "Set effort"),
    # Glenn, 2026-12-04: "change \"/switch\" to \"/account\" which is a much better name" (the account command, then
    # /select), and "Make sure the help is updated.". The row is verb and object (AGENTS.md "Fixed text is short"); the
    # docs say the AI is told to go on after the switch (docs/accounts.md "After a switch the AI goes on by itself").
    (["/account <email>"], "/account", "Switch account"),
    (["/logout"], "/logout", "Log out"),
    (["/update"], "/update", "Update all harnesses"),
    (["/usage"], "/usage", "Show usage"),
    (["/agents"], "/agents", "Show agents"),
    (["/info"], "/info", "Show info"),
    (["/help"], "/help", "Show help"),
    (["/quiet"], "/quiet", "Mute sounds"),
    (["/loud"], "/loud", "Unmute sounds"),
    (["/restart"], "/restart", "Restart window"),
    (["/close"], "/close", "Close session"),
    (["/close all"], "/close", "Close all sessions"),
    (["/quit"], "/quit", "Quit window"),
]

# The commands the sheet leaves out: they work when typed, but the sheet lists what a person uses, and configuring nexus
# is done by talking with your AI (Glenn, 2026-12-02: "I want to make the way we configure nexus to be TALKING WITH
# YOUR AI", "using nexus via slash and hotkeys is great", "but we don't configure it that way, TALKING WITH YOUR AI is
# the UI"; "Secrets are handled by talking with you. That's configuration." "Same with fleet."). /secrets opens the
# vault (a secret is still entered only in the vault's own field, never in the chat): configuration.
_UNLISTED_COMMANDS = ["/secrets"]

# Commands taken out, and the one line a person who types one is told instead (never sent to the AI). Glenn,
# 2026-12-02: "Standardize on /select <account>", "remove switch"; of /login and /select, "Maybe there is no need to
# have two separate commands. They both need to the same thing exactly"; 2026-12-04, the one account command renamed:
# "change \"/switch\" to \"/account\" which is a much better name".
_REMOVED_COMMANDS = {"/select": "Use /account <email>.", "/switch": "Use /account <email>.",
                     "/login": "Use /account <email>."}

# Forms the sheet leaves out because what they show is already on the screen (Glenn, 2026-12-02: "show goal is not
# needed.... it's on the screen dummy."). Typed, they still work.
_UNLISTED_FORMS = ["/goal"]

def _command_rows(config):
    # Each row of _COMMAND_HELP, with command_help's rewording of a form it shows and its new forms after them.
    extra = dict(config.get("command_help", {}))
    rows = []
    for forms, command, text in _COMMAND_HELP:
        for form in forms:
            if form in extra:
                text = extra.pop(form)
        # A form left off the sheet still works typed, and keeps its usage line (_command_usage).
        if [f for f in forms if f in _UNLISTED_FORMS]:
            continue
        # A command a fork took out of _COMMANDS leaves the sheet with it.
        if command in _COMMANDS:
            rows.append({"id": command, "keys": list(forms), "chords": [], "text": text})
    for form, text in extra.items():
        rows.append({"id": form.split(" ")[0], "keys": [form], "chords": [], "text": text})
    # A command with no line above still shows, unexplained, so a missing line is seen (and the help test fails).
    for name in _COMMANDS:
        if name not in _UNLISTED_COMMANDS and not [r for r in rows if r["id"] == name]:
            rows.append({"id": name, "keys": [name], "chords": [], "text": ""})
    return rows

def _command_usage(name):
    # The rows of one command, for the line that says how to use it.
    return [forms[0] + ": " + text for forms, command, text in _COMMAND_HELP if forms[0].split(" ")[0] == name]

# The one short line for a window command prompt_key could not run (its words, split): what is wrong with what was
# typed, never that it was a command (Glenn, 2026-12-01: "Please do not show me noise like this").
_COMMAND_PROBLEMS = {
    "/quiet": "/quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on.",
    "/loud": "/loud takes nothing after it: it turns sounds back on.",
    "/quit": "/quit takes nothing after it: type /quit alone to quit this window.",
    "/load": "/load takes nothing after it: it opens this AI's archived sessions, as Command-L does.",
    "/terminal": "/terminal takes nothing after it: it opens a terminal tab, as Command-T does.",
    "/merge": "/merge takes nothing after it: it merges every session of this AI into one.",
    "/close": "/close takes nothing after it but all: /close all closes every session of this AI.",
    "/logout": "/logout takes nothing after it: it signs out of this conversation's account.",
    "/secrets": "Use /secrets, /secrets NAME or /secrets set NAME.",
}

def _command_problem(words):
    name = words[0]
    if name in _COMMAND_PROBLEMS:
        return _COMMAND_PROBLEMS[name]
    if name == "/account":
        # Their keys bind whenever the prompt is open and no picker is (handle, "window"): a picker is up.
        return "Close the open picker first, then press Enter on " + name + "."
    usage = _command_usage(name)
    return name + " takes nothing after it." + (" " + usage[0] if usage else "")

# Every Nexus slash command: where it is answered, and whether it needs the model (docs/policy.md, "The command table").
# Glenn, 2026-11-30: "while i was stuck in out of credits, /info didn't work" and "you should think about all the slash
# commands and which ones MUST wowrk even when out of credits."; of the ones that need the model, "I'd prefer if you just
# queue these up or discard them. I don't need chatty responses."
#
# A command Nexus itself answers, or one that changes the conversation's own settings, runs in every state (out of
# credits, signed out, mid-turn) and is never sent to the AI as a prompt: prompt_command below is these names, which
# keeps the account reminder's Enter and the window's sign-in off them. Only a command that needs the model to do work
# may wait, with no notice: it goes as a prompt does. None of Nexus's own does. A line starting with "/" that is not here
# goes to the AI as any prompt does, with no notice.
#
# Each row: (where it is answered, whether it needs the model). "window" is this policy (prompt_key and the key bindings below) and src/view.cpp promptKey; "server" is
# server/conversation.star's _command, applied by Hub::applyMessage, which marks each answer so hide mode shows it. The
# window sends a server command up as the person's text, and the server answers it and never hands it to a driver
# (sync_unit every_command_answered_out_of_credits_and_signed_out answers each server row; the list there and
# conversation.star's _command change with this table).
_COMMANDS = {
    # Where the person stands.
    "/help": ("window", False),
    "/info": ("server", False),
    "/update": ("server", False),
    "/usage": ("server", False),
    "/agents": ("server", False),
    # The way out: another account (signed in, or signed in to first: /account), a sign-out.
    "/account": ("window", False),
    "/logout": ("window", False),
    # The conversation's own settings. /model and /effort alone open the window's picker, whose choice the server sets.
    # /goal <text> stores the goal (a setting), and its text then goes as the person's own prompt, as any prompt does.
    # /compact only marks the next turn to start from Nexus's own transcript handoff (compact_context): it asks the
    # model for nothing. /clear signed out clears the window's own copy (clear_local).
    "/model": ("server", False),
    "/effort": ("server", False),
    "/goal": ("server", False),
    # /name <words> names the session in its AI's list; /name clear clears the name; /name alone answers with the name
    # (the server keeps it: SessionInfo name).
    "/name": ("server", False),
    "/compact": ("server", False),
    # /merge: the window shows the merged session once the server makes it, and the server does the rest (docs/merge.md).
    "/merge": ("window", False),
    "/clear": ("server", False),
    "/quiet": ("window", False),
    "/loud": ("window", False),
    "/secrets": ("window", False),
    # Control of the session and the window.
    "/stop": ("window", False),
    # /load opens the Load modal of the AI's archived sessions, as Command-L does (the same window command).
    "/load": ("window", False),
    # /new [name] makes a new session of the tab's AI, as Command-N does, and names it as /name does; /terminal opens a
    # terminal tab, as Command-T does (the same window commands).
    "/new": ("window", False),
    "/terminal": ("window", False),
    "/close": ("window", False),
    "/restart": ("window", False),
    "/quit": ("window", False),
}

# The commands that run in every state and never go to the AI as a prompt: every one that needs no model.
_NEXUS_COMMANDS = [name for name, (answered, needs_model) in _COMMANDS.items() if not needs_model]

# Whether a prompt's text is a Nexus command (/help, or a name of prompt_commands, stock _NEXUS_COMMANDS): such a command
# runs directly, in every state, and is never held, queued behind a bubble or sent to the AI as a prompt (AGENTS.md "Slash
# commands run directly"). Any other text, a line starting with "/" that is no command among it, is a prompt, and keeps
# every row of the LOCKED table (AGENTS.md "Prompts and sending"; "a `/` line nexus does not know goes to the AI as any
# prompt").
def _nexus_command(text, config):
    words = text.split()
    return bool(words) and (words[0] == "/help" or words[0] in config.get("prompt_commands", _NEXUS_COMMANDS))

# The three keys that send from the prompt, as prompt_key gets them (view.cpp submitPromptKey): Enter, Command-Enter
# (the full send) and Command-Shift-Enter (the force full send).
_PROMPT_SEND_KEYS = ["Enter", "Command+Enter", "Command+Shift+Enter"]

# The same three as the window's chords, for the bindings a typed command makes (/account, /model and /effort alone).
def _send_chords(config):
    keys = config.get("ui_keys", {})
    return [keys.get("submit", "Enter"), keys.get("queue", "Command+Enter"), keys.get("force_send", "Command+Shift+Enter")]

# Whether a prompt's text is a slash command the window or the server runs itself, never a prompt for the AI: a Nexus
# command (_nexus_command), a window command (_COMMANDS "window") or one taken out (_REMOVED_COMMANDS). A slash command
# is local, so each of the three send keys runs it as Enter does (Glenn, 2026-12-08: "if I go just "/info" and then try
# to full send cmd-shift-enter, it wont send. please make sure any slash command can do enter, cmd-enter,
# cmd-shift-enter."): there is no queue to send or AI to interrupt for a command. prompt_key decides this once, at its
# top, so a command added later gets all three keys with nothing more. A "/" line that is no command is a prompt, and
# keeps every row of the LOCKED table (AGENTS.md "Prompts and sending").
def _slash_command(text, config):
    words = text.split()
    if not words:
        return False
    if _nexus_command(text, config) or words[0] in _REMOVED_COMMANDS:
        return True
    answered, needs_model = _COMMANDS.get(words[0], ("", True))
    return answered == "window" or not needs_model

# The keys that open the model and effort pickers on an AI's prompt; a repeat of a picker's own key steps to its next
# choice. A fork changes or empties them with model_effort_keys in its config.
_MODEL_EFFORT_KEYS = {"Command+M": "model", "Command+E": "effort"}

# The keys that toggle hide mode, on every tab (docs/policy.md, "Hide mode"). Command-H (Glenn, 2026-11-30: "For
# example, if I go cmd-h"); macOS's own Hide in the application menu loses the key (src/key_forward.h). A fork changes
# or empties them with hide_mode_keys in its config.
_HIDE_MODE_KEYS = ["Command+H"]

# The keys that reload a dashboard tab's page, as a browser's reload does: its page and code fetched again from the
# server (Glenn, 2026-11-30: "add this functionality for any dashboard with cmd-r"). None by default (Glenn,
# 2026-12-02: "Remove the \"reload this dashboard' it's not really necessary."): a page that failed to load tries again
# on its own every 10 seconds (src/board.cpp kRetrySeconds). A person binds it with reload_dashboard_keys in their
# config; bound, it is on dashboard tabs only, and /help lists it.
_RELOAD_DASHBOARD_KEYS = []

# The draft that closes the session the tab shows with a final close (close_session), as /close did before it closed at
# once (2026-12-08). A fork rewords it with close_session in its config.
_CLOSE_SESSION = {
    "confirm": "/close confirm",
}

def _close_words(config):
    words = dict(_CLOSE_SESSION)
    words.update(config.get("close_session", {}))
    return words

# Two shapes that meet are one shape (Glenn, 2026-12-05: "Maybe you could make the menus for sessions a unified bubble?
# eg. "Rowan" and then one nice bubble, all inner and outer edges rounded as the two join." and "I think this is our
# design language. No square edges."). A menu that drops from a tab (the session menu, and on a touch screen the
# account menu) is drawn with the tab's highlight as one filled shape in the menu's fill: the gap between them bridged,
# every outer corner rounded (the tab's at tab_style selected_radius, the menu's at account_menu radius), and every inner
# corner where the tab's edge meets the menu's a concave fillet of join_radius points, which shrinks with the step
# between the edges when the step is narrower (src/joined_shape.h, the one builder: view.cpp joinedPanel). join False
# draws the menu as its own box under the tab again. A fork changes either in account_menu in its config.
_JOIN_DEFAULTS = {
    "join": True,
    "join_radius": 10,
}

def _account_menu(config):
    menu = dict(_JOIN_DEFAULTS)
    menu.update(config.get("account_menu", {}))
    return menu

# The window's modals, as data (Glenn, 2026-12-04: "There should be standardized code that can just be called by
# starlark to create these type of model dialogs", "All modals should be one thing, with configuration passed in from
# starlark", "There should be no duplication across different models."). The window draws every one with the same code
# (src/view.cpp modalCard): a rounded card centred on the whole window over the dimmed window, the pulsing orange
# outline, and the question (Glenn, 2026-12-04: "no rounded yes/no buttons", "just the question.", "enter/esc are
# implicit.", "we are MINIMAL here"): Enter answers it, on its press, and Escape (or a press outside the card) backs out.
# A modal has no buttons and nothing on its card confirms (Glenn, 2026-12-05: "There is not any YES or NO buttons.").
# A declaration says only what differs from _MODAL_DEFAULTS: its title, its lines ({name} fields the window fills: {ai},
# {account}, {session}), the action Enter runs (one the window knows: window_app.h kModalActions), and own_cue
# when that action plays its own cue (a session closed plays the close cue, never the accept cue as well). Every modal
# plays the same cancel cue (sounds.cancel); Enter plays accept_cue, "confirm" (sounds.confirm) unless the declaration says
# "select", the generic selection sound (sounds.select, the tab's "bloop"). A fork rewords or adds one with `modals` in
# its config, by id, over these.
_MODAL_DEFAULTS = {
    "lines": [],
    "fields": [],
    "own_cue": False,
    "cancel_cue": True,
    "open_cue": False,
    "accept_cue": "confirm",
    # The title is centred across the card (Glenn, 2026-12-04: "CENTER THE TITLE HORIZONTALLY"); "left" is the other.
    "title_align": "center",
    # The title in the message card's large type; "body" is the other.
    "title_size": "large",
}

def _modals(config):
    text = config.get("ui_text", {})
    sign_out = text.get("sign_out_title", "Log out")
    declared = {
        # Command-W on an AI's tab: "Archive <session name>?" and nothing else, the name the session menu shows ({session};
        # its fresh-session word, ui_text session_unnamed, when it has none). Enter archives, Escape cancels; there are
        # no buttons (Glenn, 2026-12-05: "there is no \"yes\". The archive is just a simple modal with nothing in it
        # except \"Archive <session name>?\" and enter archives, esc cancels. Got it? There is not any YES or NO
        # buttons.").
        # It shows with a cue of its own, the close cue's higher note (open_cue; Glenn, 2026-12-04: "or possibly, play the
        # sound when it shows?", "the higher pitched on", "then the exit sound makes sense"), so backing out has
        # something to answer.
        # Enter plays the generic selection sound alone, the tab's "bloop", never the close
        # cue on top (Glenn, 2026-12-05: "can you please make sure when I go \"enter\" in archive session, it just plays
        # the same \"bloop\" as tab selection? This is our generic \"selection\" sound see.").
        "archive_session": {"title": "Archive {session}?", "action": "archive_session", "accept_cue": "select", "open_cue": True},
        # Command-W on the AI's last session, when it is dirty: "Clear <session name>?", and Enter does what /clear does
        # (Glenn, 2026-12-08: of /close on the last session, "/close becomes /clear", then "Same for if I do cmd-w" and
        # "(but cmd-w always has the confirm, if the session is dirty)"). Clean, it clears with no question.
        "clear_session": {"title": "Clear {session}?", "action": "clear_session", "accept_cue": "select", "open_cue": True},
        # /logout: which account, in the question alone.
        "logout": {"title": sign_out + " of {account}?", "action": "logout"},
        # The window's own dialogs, drawn by the same modal (no title bar, no close box, no buttons: Glenn, 2026-12-05,
        # of the toolkit dialogs they were: "They do not match the style of nexus."); only the window opens them.
        # The server dialog (iOS, where nothing names the server): what to type, and the field for it, an example in
        # it while it is empty; the reason the last Enter was not taken goes under it. Enter keeps a good address.
        "server": {
            "title": text.get("server_description", "Your login and the server's name, as user@host."),
            "fields": [{"kind": "address", "placeholder": text.get("server_placeholder", "you@your-mac.your-tailnet.ts.net")}],
            "action": "server",
            # A sentence saying what to type, in the body type, so it stays two lines on an iPhone.
            "title_size": "body",
        },
        # The secret dialog (docs/secrets.md): one line saying what to paste ({ask}) and the masked field; Enter or a paste
        # gives it (Glenn, 2026-12-03: "It could be just a simple wide rounded box with one text and a big entry dialog.").
        "secret": {"title": "{ask}", "fields": [{"kind": "secret"}], "action": "secret"},
        # The vault's pages: which entry ({account}: {what}) and a word about it ({why}: "No secrets yet.", why it could
        # not be read; a line that comes out empty is not drawn). Its list of names is the selection dialog under this
        # title; a stored entry is vault_entry, its value masked and shown only while a press holds it.
        "vault": {"title": "{account}: {what}", "lines": ["{why}"], "action": "vault"},
        "vault_entry": {"title": "{account}: {what}", "fields": [{"kind": "held"}], "action": "vault"},
    }
    for name, change in config.get("modals", {}).items():
        merged = dict(declared.get(name, {}))
        merged.update(change)
        declared[name] = merged
    modals = {}
    for name, declaration in declared.items():
        modal = dict(_MODAL_DEFAULTS)
        modal.update(declaration)
        modals[name] = modal
    return modals

# /help: a full-window sheet over the whole page (Glenn, 2026-12-01: "I suggest a full screen popup over the whole page,
# with cancel on ESC to leave it. And separate out a nice display of the slash commands and the keyboard commands,
# grouped nicely by function if possible."). The policy answers the help event with the sheet, as data: its words, its
# two sections, each section's groups in order, each group's rows, and the look and layout numbers the window draws
# it with. Every row comes from the live tables and bindings below (_COMMAND_HELP and _COMMANDS, the config's key
# maps), so a key rebound in config shows rebound. Which group a row goes in is help.groups, by the row's id: a
# person changes a group, its title or its order with one setting (`nexus_ui` set `help.groups`), live, with no
# rebuild. A row no group names still shows, in a last group of its section (help.more_title), and the sheet lists it
# under "ungrouped", which the shipped sheet keeps empty (tests/policy/help_sheet.cpp).

# No key opens the sheet: /help does (Glenn, 2026-12-05: "I don't believe the help hotkey works. or at least, I can't
# get it to work. I don't think we need a hotkey for help anyway so please remove it."). Command-? and the help_keys
# setting are gone; the window event binds no "help" command (tests/policy/window_commands.cpp: no shortcut binds help).

# How a chord reads in the sheet, part by part, as a Mac keyboard prints it (Glenn, 2026-12-02: "When you are on a mac,
# you should show keys as on a mac.", "or on mac, shift-return :)", "again cmd-delete", "i have to whatever that key is
# on the left on my mac keyboard mate"): a modifier by the symbol on its key (⌘ ⇧ ⌥ ⌃), any other key by the word on
# its key ("⌘ return", "⇧ return", "⌘ delete", "⌘ esc"), never a menu glyph (↩ ⌫ ⌦ ⎋ ⇥), and arrows as arrows. A Mac
# keyboard's delete is Backspace, and forward delete is fn-delete with no key of its own, so both name "delete" and a
# row bound to both shows one key.
_HELP_KEY_NAMES = {
    "Command": "⌘", "Shift": "⇧", "Control": "⌃", "Alt": "⌥", "Option": "⌥", "Super": "◆",
    "Enter": "return", "Escape": "esc", "Tab": "tab", "Backspace": "delete", "Delete": "delete", "Space": "space",
    "ArrowUp": "↑", "ArrowDown": "↓", "ArrowLeft": "←", "ArrowRight": "→",
    "PageUp": "page up", "PageDown": "page down", "Home": "home", "End": "end", "Insert": "insert", "Help": "help",
    "Clear": "clear", "ContextMenu": "menu",
    "Backquote": "`", "-": "−",
}

# The same on Linux and Windows, as a PC keyboard prints its keys (Glenn, 2026-12-02: "Make sure the windows help and
# linux help are translated to the actual typical PC keyboards, not mac."): words, joined by "+" ("Alt+Shift+C",
# "Alt+Esc"), never a Mac symbol or the Mac's "return" and "delete". Command is the Alt key and Option the Windows
# (Super) key there, by key position (src/style.h); the window names its platform in the help and window events'
# state (src/style.h kKeyboardPlatform), and macOS and iPad read the table above. One table for both PC platforms.
_HELP_KEY_NAMES_PC = {
    "Command": "Alt", "Shift": "Shift", "Control": "Ctrl", "Alt": "Alt", "Option": "Super", "Super": "Super",
    "Enter": "Enter", "Escape": "Esc", "Tab": "Tab", "Backspace": "Backspace", "Delete": "Del", "Space": "Space",
    "ArrowUp": "↑", "ArrowDown": "↓", "ArrowLeft": "←", "ArrowRight": "→",
    "PageUp": "PgUp", "PageDown": "PgDn", "Home": "Home", "End": "End", "Insert": "Ins", "Help": "Help",
    "Clear": "Clear", "ContextMenu": "Menu",
    "Backquote": "`", "-": "−",
}

# On a PC keyboard a chord with Shift names the key pressed, not the symbol Shift makes of it: Command-Shift-? reads
# "Alt+Shift+/" (Linux reports the key's first level, "/"; Windows the shifted "?").
_HELP_PC_SHIFTED = {"?": "/", "+": "="}

def _pc_keys(platform):
    # Linux and Windows name keys as a PC keyboard does; macOS and iPad (and a caller that names none) as a Mac does.
    return platform in ["linux", "windows"]

# Mac mode (Glenn, 2026-12-02: "I would like a mode personally (mac mode), where on windows and PC, all editing uses ALT
# instead of CTRL", "so it feels the same", "Make it on by default."): on a PC keyboard (Linux, Windows) a text field
# edits as on a Mac, by key position. Alt, the key left of space, is the Mac's Command (copy, cut, paste, select all,
# undo, redo, the line's and the text's ends), the Windows (Super) key left of that is Option (word moves), and Control
# does no editing (src/edit_keys.h). Off, the field edits as a PC's does, on Control. ui_flags.mac_mode, on by default;
# no effect on macOS or iPad. Nexus's own chords are on Command (Alt) either way, and win over the field's keys as on
# macOS: Command-Left/Right switch tabs, Command-Up/Down go to the transcript's top and bottom, Command-Backspace clears
# the prompt.
def _mac_mode(config):
    return config.get("ui_flags", {}).get("mac_mode", True)

# The prompt's own editing keys (ui_keys) as this platform's mode has them: with mac mode off on a PC keyboard, copy,
# cut and paste are Control's where the config gives them on Command, as a PC's text fields have them.
def _ui_keys(config, platform = "macos"):
    keys = dict(config.get("ui_keys", {}))
    if _pc_keys(platform) and not _mac_mode(config):
        for name, default in [("copy", "Command+C"), ("cut", "Command+X"), ("paste", "Command+V")]:
            chord = keys.get(name, default)
            if chord.startswith("Command+"):
                keys[name] = "Control+" + chord[len("Command+"):]
    return keys

# One section with no heading: the groups flow down the columns in this order, balanced (Glenn, 2026-12-02: "Yeah the
# balance is challenging"; a command's row reads as one from its key, so no "Slash commands" or "Keyboard" heading).
_HELP_SECTIONS = [
    {"id": "all", "title": ""},
]

# The groups (Glenn, 2026-12-02: "OK so maybe essentials are just window things then. hotkey and ESC and show help.",
# "So maybe \"Prompt\" and \"AI\" is better.", "the essentials of keys are... how to work with prompts and quote and
# send your shit"). In this order they fall into three columns of nearly one height: Essentials, AI and Sound; Prompt
# and Tabs; Conversation and Model and account. The rows a fork may list back (help.unlisted) keep a place in the group
# they belong to. With the help key gone (2026-12-05), Essentials' "show help" is /help's row, which keeps the owner's
# "hotkey and ESC and show help" and the three columns' balance (help_overlay_unit popupOverADimmedWindow).
# quote_click sits with hide_mode (Glenn, 2026-12-02: double-click and Command-H are the output window).
# The Reopen terminal row left the Tabs column more than two rows taller than the first otherwise.
_HELP_GROUPS = [
    {"title": "Essentials", "items": ["overlay", "escape", "/help", "hide_app", "zoom_in", "zoom_out"]},
    {"title": "AI",
     "items": ["model", "effort", "/update", "stop", "prompt_history", "hide_mode", "quote_click",
               "account_switch", "account_shortcut",
               "account_picker_shortcut", "picker", "complete", "limit_account", "limit_model", "scroll_page",
               "scroll_top", "scroll_bottom", "find_open", "find_next", "find_previous", "find_bar_step",
               "find_bar_close"]},
    {"title": "Sound", "items": ["/quiet", "/loud"]},
    {"title": "Prompt",
     "items": ["hold", "send_now", "force_send", "newline", "clear_draft", "select_edge", "word_move",
               "word_delete", "line_move", "clipboard", "remove_attachment", "select_message", "quote_selected",
               "copy_message"]},
    {"title": "Tabs",
     "items": ["tab_select", "tab_step", "session_new", "/new", "session_archive", "session_step", "terminal_open",
               "/terminal", "tab_close", "terminal_reopen", "tab_move", "dashboard_reload", "tab_type"]},
    {"title": "Conversation", "items": ["session_load", "/load", "/clear", "/compact", "/merge", "/goal", "/name", "/stop"]},
    # The account command first: "It's the first thing you should know about." (Glenn, 2026-12-02, of it as /select)
    {"title": "Model and account", "items": ["/account", "/model", "/effort", "/logout", "/usage", "/agents", "/info"]},
]

# The sheet's look and layout (docs/ui-configuration.md, "The help sheet"). Sizes are points at the reference window,
# scaled with the window's width and height between min_scale and max_scale (and with the text scale); every other
# length is in ems of the row text. The number of columns is the most that fit the window, measured from the widest key
# and the widest line each group holds, up to max_columns: the groups flow down the columns in order, balanced; narrow,
# one column. It is a popup card in the window's
# middle, sized to what it holds, the margin inside it and the same again around it (Glenn, 2026-12-02: "Can we make the
# help dialog more compact. Maybe even cut out the logo at the top.", "Maybe just fit it in as a popup over the
# overlay?"): the gaps are tight; the type stays the row size it was.
_HELP_LAYOUT = {
    "reference_width": 1728, "reference_height": 1117, "min_scale": 0.8, "max_scale": 1.5,
    "title_size": 26, "intro_size": 20, "section_size": 23, "heading_size": 20, "key_size": 20, "text_size": 20,
    "title_weight": 700, "section_weight": 700, "heading_weight": 700, "key_weight": 600, "text_weight": 400,
    "line_height": 1.35, "row_gap": 0.25, "heading_gap": 0.35, "group_gap": 1.0, "section_gap": 0.5,
    "intro_gap": 1.1, "margin": 1.3, "column_gap": 2.0, "key_gap": 0.8, "max_columns": 3,
    "pill_padding_x": 0.42, "pill_padding_y": 0.08, "pill_radius": 0.32, "pill_gap": 0.35,
    # The banner (help.banner): at most a fifth of the window's height, at least 5 ems while it has room; its word from
    # 3.1% to 37% across the image, and a tenth of the image kept past it when a narrow window crops the right; its fades
    # into the sheet, as shares of the drawn image; its gap above the intro.
    "banner_max_height": 0.2, "banner_min_height": 5, "banner_word_left": 0.031, "banner_word_right": 0.37,
    "banner_keep": 0.1, "banner_fade_left": 0.025, "banner_fade_right": 0.16, "banner_fade_top": 0.14,
    "banner_fade_bottom": 0.38, "banner_gap": 0.5,
}

# OKLCH, from the window's palette: the canvas (ui_colors.background #0c0f13), its white text, the scanner's blue
# (#86c5ff) for the group headings, and the code fill (#303030) for each key.
_HELP_COLORS = {
    "background": "oklch(0.155 0.009 255)",
    "title": "oklch(0.97 0 0)",
    "intro": "oklch(0.82 0.004 255)",
    "section": "oklch(0.97 0 0)",
    "heading": "oklch(0.80 0.105 244)",
    "key": "oklch(0.985 0 0)",
    "key_fill": "oklch(0.30 0.008 255)",
    "text": "oklch(0.74 0.006 255)",
    "rule": "oklch(0.32 0.008 255)",
}

def _help_config(config, platform = "macos"):
    help = config.get("help", {})
    out = {
        # Keys named as on a PC keyboard (Linux, Windows) or as on a Mac (macOS, iPad).
        "pc": _pc_keys(platform),
        "title": help.get("title", "nexus help"),
        "intro": help.get("intro", ""),
        "close_text": help.get("close_text", "Close"),
        # The running version as the sheet's title, top left; "{version}" is the program's ("1.0.4"). Glenn, 2026-12-03:
        # "Can you please put the version in the help", "It should be in the top left mate"; "" falls back to help.title.
        "version_format": help.get("version_format", "nexus v{version}"),
        "more_title": help.get("more_title", "More"),
        # The Nexus banner (docs/nexus-banner.png, carried in the program) in place of the title text. Glenn,
        # 2026-12-01: "Can you work in the nexus banner from the github?"; off since the sheet became a popup (Glenn,
        # 2026-12-02: "Maybe even cut out the logo at the top."): help.banner true puts it back.
        "banner": help.get("banner", False),
        # How dark everything behind the popup goes, the tab strip included: 0 none, 1 black (Glenn, 2026-12-02: "it
        # does 50% darken the rest of the app", "so greys out everything, even tabs").
        "dim": help.get("dim", 0.5),
        "sections": help.get("sections", _HELP_SECTIONS),
        "groups": help.get("groups", _HELP_GROUPS),
    }
    key_names = _HELP_KEY_NAMES_PC if out["pc"] else _HELP_KEY_NAMES
    for name, defaults in [("layout", _HELP_LAYOUT), ("colors", _HELP_COLORS), ("key_names", key_names)]:
        merged = dict(defaults)
        merged.update(help.get(name, {}))
        out[name] = merged
    return out

def _chord_label(chord, names, pc = False):
    # "Command+Shift+C" reads "⌘⇧C" on a Mac; a key with a name of words stands a space after its modifiers ("⌘ esc").
    # On a PC keyboard every part is a word, joined by "+": "Alt+Shift+C", "Alt+Esc".
    if chord.endswith("++"):
        mods, key = chord[:-2], "+"
    elif "+" in chord:
        at = chord.rfind("+")
        mods, key = chord[:at], chord[at + 1:]
    else:
        mods, key = "", chord
    if pc:
        held = [m for m in mods.split("+") if m]
        if "Shift" in held:
            key = _HELP_PC_SHIFTED.get(key, key)
        return "+".join([names.get(m, m) for m in held] + [names.get(key, key.upper() if len(key) == 1 else key)])
    symbols = "".join([names.get(m, m) for m in mods.split("+") if m])
    name = names.get(key, key.upper() if len(key) == 1 else key)
    if symbols and len(name) > 1 and name[0].isalpha():
        return symbols + " " + name
    return symbols + name

# The overlay hotkey names a physical key code (UI Events "code": KeyK, Digit1, Backquote); the sheet shows the key it
# types, so "Command+KeyK" reads as Command+K does.
_CODE_KEYS = {
    "Backquote": "Backquote", "Minus": "-", "Equal": "=", "BracketLeft": "[", "BracketRight": "]", "Backslash": "\\",
    "Semicolon": ";", "Quote": "'", "Comma": ",", "Period": ".", "Slash": "/", "Space": "Space",
}

def _code_key(code):
    if code in _CODE_KEYS:
        return _CODE_KEYS[code]
    for prefix in ["Key", "Digit", "Numpad"]:
        if code.startswith(prefix) and len(code) == len(prefix) + 1:
            return code[len(prefix):]
    return code

def _by_value(keys):
    # A {chord: value} map's chords, by value, in the map's order.
    out = {}
    for chord, value in keys.items():
        out.setdefault(str(value), []).append(chord)
    return out

def _help_key_rows(config, names, pc = False, platform = "macos"):
    # Every key the window has, one idea a row: from the config's bindings (the same maps and defaults the window event
    # binds from), and the window's own keys (ui_keys, the overlay hotkey, the text area's editing keys).
    rows = []
    def row(id, chords, text, keys = None):
        chords = [c for c in chords if c]
        if not chords and keys == None:
            return
        labels = []
        for label in (keys if keys != None else [_chord_label(c, names, pc) for c in chords]):
            if label not in labels:
                labels.append(label)
        rows.append({"id": id, "keys": labels, "chords": chords, "text": text})
    ui_keys = _ui_keys(config, platform)
    submit = ui_keys.get("submit", "Enter")
    queue = ui_keys.get("queue", "Command+Enter")
    dismiss = ui_keys.get("dismiss", "Escape")
    hotkey = config.get("overlay_hotkey", {"modifiers": "Command", "code": "Backquote"})
    # Essentials.
    if config.get("hold_on_enter", False):
        row("send_now", [queue], "Send queue")
        row("force_send", [ui_keys.get("force_send", "Command+Shift+Enter")], "Force full send")
        row("hold", [submit], "Add prompt to queue")
    else:
        row("send_now", [submit], "Send prompt")
        row("hold", [queue], "Add prompt to queue")
    window_keys = _by_value(config.get("window_keys", _WINDOW_KEYS))
    row("stop", window_keys.get("stop", []), "Stop AI")
    row("escape", [dismiss], "Close menu or hide nexus")
    row("overlay", [hotkey.get("modifiers", "Command") + "+" + _code_key(hotkey.get("code", "Backquote"))], "Show or hide nexus")
    # Model and account.
    for chord, kind in config.get("model_effort_keys", _MODEL_EFFORT_KEYS).items():
        if kind in ["model", "effort"]:
            row(kind, [chord], "Choose " + kind)
    switch = _by_value(config.get("account_switch_keys", {}))
    row("account_switch", switch.get("-1", []) + switch.get("1", []), "Switch account (empty prompt)")
    picker = config.get("account_picker_keys", {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"})
    row("picker", list(picker.keys()), "Move, pick or close menu")
    row("complete", ["Tab"], "Complete model or effort")
    limits = config.get("limit_choice_keys", {"account": "Command+Shift+A", "model": "Command+Shift+O"})
    row("limit_account", [limits.get("account", "")], "At limit: other account")
    row("limit_model", [limits.get("model", "")], "At limit: other model")
    for chord, command in config.get("account_shortcuts", {}).items():
        row("account_shortcut", [chord], "Account: " + command)
    for chord, command in config.get("account_picker_shortcuts", {}).items():
        row("account_picker_shortcut", [chord], "Account menu: " + command)
    # Tabs.
    tabs = [window_keys.get("tab_" + str(n), [None])[0] for n in range(1, 11)]
    tabs = [c for c in tabs if c]
    if len(tabs) > 2:
        row("tab_select", tabs, "Go to tab 1 to " + str(len(tabs)), [_chord_label(tabs[0], names, pc) + " … " + _chord_label(tabs[-1], names, pc)])
    else:
        row("tab_select", tabs, "Go to tab by number")
    step = _by_value(config.get("tab_navigation", {"Command+ArrowLeft": -1, "Command+ArrowRight": 1}))
    row("tab_step", step.get("-1", []) + step.get("1", []), "Previous or next tab")
    row("session_new", window_keys.get("new_session", []), "New session with this AI")
    row("session_step", window_keys.get("previous_session", []) + window_keys.get("next_session", []),
        "Session menu: previous or next")
    row("terminal_open", window_keys.get("open_terminal", []), "Open terminal")
    # The one row that closes anything: the window's close key closes a terminal's tab, and does nothing on an AI's or
    # the sprint's (their groups are not closable, _BUILTINS). Glenn, 2026-12-02: "there is no close tab!", "only the
    # fucking terminal", "cmd-w".
    row("tab_close", window_keys.get("close_tab", []), "Close terminal")
    row("terminal_reopen", window_keys.get("reopen_terminal", []), "Reopen terminal")
    row("session_archive", window_keys.get("close_tab", []), "Archive session")
    row("session_load", window_keys.get("archived_sessions", []), "Load session")
    move = _by_value(config.get("tab_reorder", {"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1}))
    row("tab_move", move.get("-1", []) + move.get("1", []), "Move tab left or right")
    row("dashboard_reload", config.get("reload_dashboard_keys", _RELOAD_DASHBOARD_KEYS), "Reload dashboard")
    for plugin in config.get("tab_types", []):
        for key, verb in [("open", "Open"), ("close", "Close"), ("invoke", "Run")]:
            if plugin.get(key) and config.get("tab_kinds", {}).get(plugin["id"], True):
                row("tab_type", [plugin[key]], verb + " " + plugin.get("title", plugin["id"]))
    # Reading the conversation.
    scroll = _by_value(config.get("transcript_scroll_keys", {
        "Command+Option+ArrowUp": "top", "Command+Option+ArrowDown": "bottom", "Control+ArrowUp": "top",
        "Control+ArrowDown": "bottom", "PageUp": "page_up", "PageDown": "page_down"}))
    row("scroll_page", scroll.get("page_up", []) + scroll.get("page_down", []), "Scroll page")
    row("scroll_top", scroll.get("top", []), "Go to oldest")
    row("scroll_bottom", scroll.get("bottom", []), "Go to newest")
    row("hide_mode", config.get("hide_mode_keys", _HIDE_MODE_KEYS), "Hide or show AI chatter")
    row("quote_click", [], "Quote in prompt", ["double-click"])
    selection = _by_value(config.get("output_selection_keys", _OUTPUT_SELECTION_KEYS))
    row("select_message", selection.get("previous", []) + selection.get("next", []), "Select message")
    row("quote_selected", selection.get("quote", []) + selection.get("dismiss", []), "Quote or drop selection")
    row("copy_message", config.get("copy_message_keys", _COPY_MESSAGE_KEYS), "Copy message")
    # Find.
    find = _by_value(config.get("find_keys", _FIND_KEYS))
    row("find_open", find.get("open", []), "Find in conversation")
    row("find_next", find.get("next", []), "Next match")
    row("find_previous", find.get("previous", []), "Previous match")
    bar = _by_value(config.get("find_bar_keys", _FIND_BAR_KEYS))
    row("find_bar_step", bar.get("next", []) + bar.get("previous", []), "In find: next or previous")
    row("find_bar_close", bar.get("close", []), "Close find")
    # Editing the prompt: the text area's own keys, and the bindings that act on the draft.
    row("newline", ["Shift+Enter"], "New line")
    # The prompt's history: in an empty prompt, Up recalls what was sent in this session, Down goes back (ui_flags
    # prompt_history; Glenn, 2026-12-04: "make up/down select through a list (with repeat) of things I have typed").
    if config.get("ui_flags", {}).get("prompt_history", True):
        row("prompt_history", [ui_keys.get("history_previous", "ArrowUp"), ui_keys.get("history_next", "ArrowDown")],
            "Prompt history (empty prompt)")
    row("clear_draft", config.get("clear_draft_keys", ["Command+Backspace", "Command+Delete"]), "Clear prompt, queue and attachments")
    edge = _by_value(config.get("prompt_selection_shortcuts", {"Command+Shift+ArrowLeft": "start", "Command+Shift+ArrowRight": "end"}))
    row("select_edge", edge.get("start", []) + edge.get("end", []), "Select to start or end")
    # The text area steps by word on Option (Alt) or Control (Prax prTextEditCommandFromKey). On a PC keyboard Alt is
    # Command, whose arrows and Backspace the window binds (tab_navigation, clear_draft_keys) ahead of the text area:
    # with mac mode the word keys are Option's by position, the Windows (Super) key's; without, Ctrl's, as a PC's text
    # fields have them.
    word = ("Super" if _mac_mode(config) else "Control") if pc else "Alt"
    row("word_move", [word + "+ArrowLeft", word + "+ArrowRight"], "Move by word")
    row("word_delete", [word + "+Backspace", word + "+Delete"], "Delete word")
    row("line_move", ["ArrowUp", "ArrowDown"], "Move up or down")
    row("clipboard", [ui_keys.get("copy", "Command+C"), ui_keys.get("cut", "Command+X"), ui_keys.get("paste", "Command+V")],
        "Copy, cut or paste")
    row("remove_attachment", [ui_keys.get("remove_attachment", "Backspace")], "Remove attachment")
    # Window.
    zoom_in = window_keys.get("zoom_in", [])
    row("zoom_in", zoom_in, "Larger text", [_chord_label(zoom_in[0], names, pc)] if zoom_in else None)
    row("zoom_out", window_keys.get("zoom_out", []), "Smaller text")
    # Command-Q is the Mac's application menu key; nothing binds Alt+Q on Linux or Windows, so no row there.
    if not pc:
        row("hide_app", ["Command+Q"], "Hide nexus (keeps running)")
    return rows

# Key rows the sheet leaves out because a person who has used a chat app, a browser or a terminal would expect them
# (Glenn, 2026-12-02: "move pick or close a menu? nooo", "silly.", "tab completion. no... obvious."), or because they
# mean something only while a card is up that names its own keys ("i have no idea about the at a limit ones"). They
# stay bound; the sheet lists what is particular to nexus ("remove all silly things please.", "standard macos feature
# sir."). In the output only ⌘H and double-click are listed (Glenn, 2026-12-02: "Remove the shift up/down,
# return/esc, copy message. all dumb.", "cmd-H and double click are the only real things to do in output window mate";
# his "and click drag." was taken back the same evening: "Remove click drag from help. that's obvious."); the window
# commands are left out ("like closing session, quit window -- these are just ESC"), but for /help, listed in Essentials
# as the one way to open the sheet since its key went (2026-12-05).
# help.unlisted replaces the list. The transcript's top and bottom are listed again since they moved from Command-Up/Down
# (which open the session menu now) to Command-Option-Up/Down, a chord nobody would guess.
_HELP_UNLISTED = [
    "picker", "complete", "limit_account", "limit_model", "scroll_page", "find_open",
    "find_next", "find_previous", "find_bar_step", "find_bar_close", "select_edge", "word_move", "word_delete",
    "line_move", "clipboard", "remove_attachment", "zoom_in", "zoom_out", "hide_app", "select_message",
    "quote_selected", "copy_message", "/restart", "/close", "/quit",
]

def _help_sheet(config, platform = "macos", version = ""):
    help = _help_config(config, platform)
    names = help["key_names"]
    pc = help["pc"]
    hidden = config.get("help", {}).get("unlisted", _HELP_UNLISTED)
    rows = _command_rows(config) + _help_key_rows(config, names, pc, platform)
    if not config.get("tab_kinds", {}).get("terminal", True):
        rows = [row for row in rows if row["id"] not in ["/terminal", "terminal_open", "terminal_reopen", "tab_close"]]
    unlisted = []
    for row in rows:
        if row["id"] in hidden:
            unlisted.extend(row["chords"])
    rows = [row for row in rows if row["id"] not in hidden]
    for n, row in enumerate(rows):
        row["n"] = n
    # A group stands in the section it names (the first one when it names none) and takes its rows by id, a command's
    # or a key's alike; a row no group takes goes in a last group, more_title, at the end of the last section.
    placed = {}
    sections = []
    first = help["sections"][0]["id"] if help["sections"] else ""
    for section in help["sections"]:
        groups = []
        for group in help["groups"]:
            if group.get("section", first) != section["id"]:
                continue
            members = []
            for item in group.get("items", []):
                for row in rows:
                    if row["id"] == item and not placed.get(row["n"]):
                        placed[row["n"]] = True
                        members.append(row)
            if members:
                groups.append({"title": group["title"], "rows": members})
        sections.append({"id": section["id"], "title": section["title"], "groups": groups})
    more = [r for r in rows if not placed.get(r["n"])]
    if more and sections:
        sections[-1]["groups"].append({"title": help["more_title"], "rows": more})
    ungrouped = []
    for row in rows:
        if not placed.get(row["n"]) and row["id"] not in ungrouped:
            ungrouped.append(row["id"])
    ui_keys = config.get("ui_keys", {})
    send = ui_keys.get("queue", "Command+Enter") if config.get("hold_on_enter", False) else ui_keys.get("submit", "Enter")
    # The intro is read over the whole window, so it names no place on the page, only the keys that send: with
    # hold_on_enter, Enter adds the prompt to the queue and the queue chord sends it (Glenn, 2026-12-02: "\"Add prompt
    # to queue\"", "\"cmd-enter\" -> \"Send queue\""); without it, Enter sends (help.intro replaces it).
    if config.get("hold_on_enter", False):
        keys = (_chord_label(ui_keys.get("submit", "Enter"), names, pc) + " queues, " + _chord_label(send, names, pc) + " sends.")
    else:
        keys = _chord_label(send, names, pc) + " sends."
    intro = help["intro"] or ("Type to talk to this tab's AI: " + keys)
    out = []
    for section in sections:
        groups = []
        for group in section["groups"]:
            groups.append({"title": group["title"],
                           "rows": [{"id": r["id"], "keys": r["keys"], "chords": r["chords"], "text": r["text"]}
                                    for r in group["rows"]]})
        out.append({"id": section["id"], "title": section["title"], "groups": groups})
    dismiss = ui_keys.get("dismiss", "Escape")
    return {
        # The title is the running version, top left (Glenn, 2026-12-03: "It should be in the top left mate", "or just
        # nexus v.1.0.4"); help.title when the version is unknown or version_format is "".
        "title": help["version_format"].replace("{version}", version) if version and help["version_format"] else help["title"],
        "banner": bool(help["banner"]),
        "dim": help["dim"],
        "intro": intro,
        "version": "",
        "close": {"keys": [_chord_label(dismiss, names, pc)], "text": help["close_text"]},
        "sections": out,
        "ungrouped": ungrouped,
        "unlisted": unlisted,
        "layout": help["layout"],
        "colors": help["colors"],
    }

# Keys of a focused AI-output selection. Enter quotes it into the prompt. (A double-click quotes a paragraph straight
# into the prompt and makes no selection: AGENTS.md, AI tabs.)
_OUTPUT_SELECTION_KEYS = {"Shift+ArrowUp": "previous", "Shift+ArrowDown": "next", "Escape": "dismiss", "Enter": "quote"}
# Copy the message holding the output selection, or the newest reply, as its Markdown source.
_COPY_MESSAGE_KEYS = ["Command+Shift+C"]
# The find bar: open it (or focus it), and step through its matches while it is open.
_FIND_KEYS = {"Command+F": "open", "Command+G": "next", "Command+Shift+G": "previous"}
_FIND_BAR_KEYS = {"Enter": "next", "Shift+Enter": "previous", "Escape": "close"}

# The window's own keys on every tab, by what they do: a tab's number (tab_1 to tab_10), larger and smaller text, a new
# terminal, closing a terminal's tab, stopping the AI. A person rebinds or unbinds any of them with window_keys in
# their config ({"<chord>": "<action>"}, the whole map), and /help shows what is bound.
_WINDOW_KEYS = dict([("Command+" + digit, "tab_" + str(pos + 1)) for pos, digit in enumerate("1234567890".elems())] + [
    ("Command+=", "zoom_in"),
    ("Command+Shift++", "zoom_in"),
    ("Command+-", "zoom_out"),
    ("Command+T", "open_terminal"),
    # Undo close (Glenn, 2026-12-05: "Let's learn what we can from rex and incorporate its good ideas"; Rex binds Undo
    # Close to the same chord): the newest terminal Command-W closed comes back in its place, its shell and scrollback as
    # they were, while terminal_undo_close_seconds have not passed (src/terminal_undo.h). Nothing was bound to it before.
    ("Command+Shift+T", "reopen_terminal"),
    # A new session of the AI whose tab is in front, shown in that tab (Glenn, 2026-12-04; AGENTS.md "Sessions";
    # src/sync/tab_sessions.h newSession). Nothing was bound to it before.
    ("Command+N", "new_session"),
    # The session menu under the AI's tab, from the keyboard: the first press opens it with the light one step from the
    # shown session (Down the next, Up the previous; the shown one keeps its mark), each press after moves the light up
    # or down a row, wrapping at the ends (ui_flags session_menu_wrap_sessions, shipped true: Glenn, 2026-12-05, "let's
    # add wrapping around, and always go +1 or -1 from the current session");
    # Enter shows the lit session, Escape closes it with no change (src/view.cpp commandSessionMenu, routeSessionMenu;
    # Glenn, 2026-12-04: "OK cmd-up/down should show the menu under the AI, and select it there, so i know which session
    # i'm using", "i then press enter to select", "or esc to abort"). One step a press (not in repeating_keys). They
    # scrolled the transcript to its top and bottom before, which moved to Command-Option-Up and Down
    # (transcript_scroll_keys).
    ("Command+ArrowUp", "previous_session"),
    ("Command+ArrowDown", "next_session"),
    ("Command+W", "close_tab"),
    # The AI's archived sessions, newest first, to load one (Glenn, 2026-12-04; AGENTS.md "Sessions"; src/view.cpp
    # archivedDialog). Bound on an AI's tab only (_window_command has no command for it; the AI tab binds it below).
    # Nothing was bound to it before.
    ("Command+L", "archived_sessions"),
    ("Command+Escape", "stop"),
])

# The window actions that still run while the session menu is open: each closes the menu, and acts as it does with the
# menu shut, on the tab the menu was under (Left and Right move it to another AI's). Glenn, 2026-12-04: "even while I
# have the menu open for the AI session menu, cmd-N should work". new_session makes a new session of that AI and shows
# it; archive_session asks to archive the session lit in the menu (the archive_session modal);
# select_tab is the tab keys, tab_navigation (Command-Left/Right) and the tab_1 to tab_10 keys (Command-1/2/3...), which
# select their tab as always; the menu follows them to an AI's tab while Command is held (ui_flags
# session_menu_follows_tab_step, src/view.cpp followSessionMenu), and they close it when that is off. Every other key
# (typing, the other bindings) is the open menu's and does nothing (src/view.cpp routeSessionMenu;
# models/SessionMenu.tla PassKey, OnlyListedLeave). A fork replaces the list with session_menu_passes in its config.
_SESSION_MENU_PASSES = ["new_session", "archive_session", "select_tab"]

def _window_command(action):
    # A window_keys action as the window's command, or None for one it does not know.
    if action.startswith("tab_") and action[4:].isdigit() and int(action[4:]) >= 1:
        return ["select_tab", int(action[4:]) - 1]
    return {"zoom_in": ["zoom", 1], "zoom_out": ["zoom", -1], "open_terminal": ["open_terminal"],
            "reopen_terminal": ["reopen_terminal"],
            "new_session": ["new_session"],
            "previous_session": ["step_session", -1], "next_session": ["step_session", 1],
            "close_tab": ["close_tab"], "stop": ["stop"]}.get(action)

# Visibility is a projection of the live tabs. Never split a drag strip, close
# a tab, or hide the only way back to a running shell on an empty roster.
def _hidden_groups(kinds, types, tabs):
    # Resolve owner rules before consulting registrations. Even a conflicting
    # plug-in id cannot make a built-in AI or dashboard optional.
    for kind in ["ai", "dashboard"]:
        if type(kinds.get(kind, True)) != "bool" or not kinds.get(kind, True):
            fail("tab_kinds: ai and dashboard must stay on")
    disabled = {}
    # A machine can keep a preference after a plug-in leaves the profile.
    # Only active registrations participate, including for tabs left open.
    for kind in ["terminal"] + [plugin["id"] for plugin in types]:
        enabled = kinds.get(kind, True)
        if type(enabled) != "bool":
            fail("tab_kinds: expected a boolean for " + kind)
        if not enabled:
            disabled[kind] = True
    if not disabled:
        return {}
    hidden = {}
    for tab in tabs:
        kind = tab["type"] if tab["kind"] == "extension" else tab["kind"]
        group = tab.get("group", "")
        hidden[group] = hidden.get(group, True) and bool(group) and kind in disabled
    return {g: True for g, off in hidden.items() if off} if False in hidden.values() else {}

def _shortcuts(config, visible, terminals):
    keys = []
    for chord, action in config.get("window_keys", _WINDOW_KEYS).items():
        command = _window_command(action)
        if not terminals and action in ["open_terminal", "reopen_terminal"]:
            continue
        if command and command[0] == "select_tab" and visible:
            if command[1] >= len(visible):
                continue
            command = ["select_tab", visible[command[1]]]
        if command:
            keys.append([chord] + command)
    return keys

def _bind(shortcuts, chord, command):
    return [k for k in shortcuts if k[0] != chord] + [[chord] + command]

# A fork orders groups, assigns tab types and grants each group's operations.
_BUILTINS = [
    {"id": "dashboards", "types": ["dashboard"], "closable": False},
    {"id": "ais", "types": ["ai"], "closable": False},
    {"id": "terminals", "types": ["terminal"], "closable": True},
]

def _tab_groups(config, plugins):
    groups = []
    by_id = {}
    assigned = {}
    for row in config.get("tab_groups", _BUILTINS):
        group = {"id": row["id"], "types": list(row.get("types", [])),
                 "closable": row.get("closable", False), "accepts_from": row.get("accepts_from", [])}
        if group["id"] in by_id:
            fail("repeated tab group " + group["id"])
        groups.append(group)
        by_id[group["id"]] = group
        for t in group["types"]:
            assigned[t] = True
    declared = dict(by_id)
    # Keep existing profiles: a registered plugin names its group directly,
    # and an explicit per-type close key enables closing in its implicit group.
    for row in _BUILTINS + [{"id": p["group"], "types": [p["id"]], "closable": bool(p.get("close"))} for p in plugins]:
        t = row["types"][0]
        if t in assigned:
            continue
        if row["id"] not in by_id:
            by_id[row["id"]] = {"id": row["id"], "types": [], "closable": row["closable"], "accepts_from": []}
            groups.append(by_id[row["id"]])
        elif row["id"] not in declared and row["closable"]:
            by_id[row["id"]]["closable"] = True
        by_id[row["id"]]["types"].append(t)
        assigned[t] = True
    return groups

def _panels(state):
    if state["tab"] == "terminal":
        return ["terminal"]
    if state["tab"] == "dashboard":
        return ["board"]
    if state["tab"] == "ai" and state["prompt_open"] and state.get("needs_sign_in", False):
        return ["account", "prompt"]
    panels = ["transcript"]
    if state["tab"] == "ai":
        if state["prompt_open"]:
            panels.extend(["account", "prompt"])
        elif state["has_status"]:
            panels.append("status")
    elif state["has_status"] and state.get("tab_count", 0) == 0:
        # No tab yet: the link's state (connecting, or why it failed) is all the window has to show.
        panels.append("status")
    return panels

def _titles(tabs, config):
    return [(t["label"][:1].upper() + t["label"][1:]) if t["kind"] == "ai" else config.get("tab_labels", {}).get(t["kind"], t["label"]) for t in tabs]

# The iPhone's form (docs/voice.md), chosen by the device's idiom (ui.idiom: "phone", "pad" or "desktop"). The app opens
# on the list of AIs (ui.menu), centred, with a microphone at the bottom: say an AI's name and what to ask, and the
# reply comes back on the list, spoken. An AI's tab opens full screen with the way back, its
# transcript and the prompt, whose microphone is plain dictation into the prompt; its replies are text. A fork turns
# both microphones off with "phone": {"voice": false}, and adds spoken forms of an AI's name with
# "phone": {"voice_names": {"zhi": ["zhi ya wen"]}}.
# The list's rows, by tab index: by kind in phone.menu_kinds' order (the dashboard, the AIs, then terminals), each kind
# in the strip's order; tabs of a kind not listed come last.
def _menu_tabs(tabs, phone):
    kinds = phone.get("menu_kinds", ["dashboard", "ai", "terminal"])
    rank = {kind: i for i, kind in enumerate(kinds)}
    order = sorted(range(len(tabs)), key = lambda i: (rank.get(tabs[i]["kind"], len(kinds)), i))
    return order

def _phone(window, state, config):
    ui = state.get("ui", {})
    phone = config.get("phone", {})
    menu = ui.get("menu", True)
    window["show_tabs"] = False
    window["reorder_tabs"] = False
    window["focus_prompt"] = False
    window["voice_mic"] = phone.get("voice", True)
    window["tab_titles"] = window.get("tab_titles") or _titles(ui.get("tabs", []), config)
    window["voice_names"] = phone.get("voice_names", {})
    tabs = ui.get("tabs", [])
    window["menu_tabs"] = [i for i in _menu_tabs(tabs, phone) if tabs[i].get("group") not in window["hidden_tab_groups"]]
    # The list's rows after the tabs: a New terminal row opens a terminal on the server (docs/terminals.md) while the
    # window can (ui.terminals); then Hide mode, Command-H's touch form, checked while it is on (the phone has no
    # account menu under a tab to hold it; docs/policy.md "Touch forms of the keys").
    rows = []
    if window["show_terminals"] and ui.get("terminals", False):
        rows.append({"title": "New terminal", "command": "open_terminal"})
    rows.append({"title": "Hide mode", "command": "hide_mode"})
    window["menu_rows"] = rows
    if menu:
        window["panels"] = ["menu"]
        return window
    panels = [p for p in window["panels"] if p != "status"]
    if state["tab"] == "ai" and state["has_status"]:
        panels.append("status")
    window["panels"] = (["back"] + panels)[:6]
    return window

def handle(event, state, config):
    if event == "quote_width":
        return config.get("quote_style", {}).get("outline_width", 3)
    if event == "quote_marks":
        return config.get("quote_style", {}).get("show_marks", False)
    if event == "help":
        return _help_sheet(config, state.get("platform", "macos"), state.get("version", ""))
    if event == "overlay":
        return config.get("overlay_hotkey", {"modifiers": "Command", "code": "Backquote"})
    if event == "lock":
        return {"idle_minutes": config.get("lock_idle_minutes", 10)}
    if event == "window":
        types = config.get("tab_types", [])
        kinds = config.get("tab_kinds", {})
        tabs = state.get("ui", {}).get("tabs", [])
        hidden = _hidden_groups(kinds, types, tabs)
        visible = [i for i, tab in enumerate(tabs) if tab.get("group") not in hidden] if hidden else []
        terminals = kinds.get("terminal", True)
        shortcuts = _shortcuts(config, visible, terminals)
        for chord in config.get("hide_mode_keys", _HIDE_MODE_KEYS):
            shortcuts = _bind(shortcuts, chord, ["hide_mode"])
        count = len(visible) or state.get("tab_count", 0)
        if count:
            # Command-Left/Right wrap round the row: the last from the first, the first from the last, menu open or not
            # (Glenn, 2026-12-09: "can you please make it so that the tab menu left/right wraps around selection", "in
            # all cases, including with menu open"). The open session menu passes this binding (_SESSION_MENU_PASSES
            # select_tab), and plain Left/Right on a focused tab at its strip's end run it (src/view.cpp strip), so this
            # is every left/right tab step's target. tab_navigation_wrap false in config.json stops them at the ends.
            for chord, direction in config.get("tab_navigation", {"Command+ArrowLeft": -1, "Command+ArrowRight": 1}).items():
                active = state["active_tab"]
                if visible:
                    active = visible.index(active) if active in visible else 0
                target = active + direction
                target = target % count if config.get("tab_navigation_wrap", True) else max(0, min(target, count - 1))
                shortcuts = _bind(shortcuts, chord, ["select_tab", visible[target] if visible else target])
            for chord, direction in config.get("tab_reorder", {"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1}).items():
                shortcuts = _bind(shortcuts, chord, ["move_tab", direction])
        if state["tab"] == "dashboard":
            for chord in config.get("reload_dashboard_keys", _RELOAD_DASHBOARD_KEYS):
                shortcuts = _bind(shortcuts, chord, ["reload_dashboard"])
        if state["tab"] == "ai":
            for chord, edge in config.get("prompt_selection_shortcuts", {"Command+Shift+ArrowLeft": "start", "Command+Shift+ArrowRight": "end"}).items():
                shortcuts = _bind(shortcuts, chord, ["select_prompt", edge])
            if state["prompt_open"] and not state.get("account_picker_open"):
                for chord, kind in config.get("model_effort_keys", _MODEL_EFFORT_KEYS).items():
                    if kind in ["model", "effort"]:
                        shortcuts = _bind(shortcuts, chord, ["account_action", "picker:" + kind])
            for chord, command in config.get("account_shortcuts", {}).items():
                shortcuts = _bind(shortcuts, chord, ["account_command", command])
            for chord, command in config.get("account_picker_shortcuts", {}).items():
                if config.get("centered_account_menu", False) and not state.get("account_picker_open") and not state.get("needs_sign_in") and command in ["previous", "next"]:
                    command = "open"
                shortcuts = _bind(shortcuts, chord, ["account_picker", command])
        groups = _tab_groups(config, types)
        tab_type = state.get("type", "") if state["tab"] == "extension" else state["tab"]
        group_id = state.get("group", "")
        group = None
        # Before its first layout a tab takes its type’s group. A permitted drag can change it.
        assigned_group = None
        for candidate in groups:
            if candidate["id"] == group_id:
                group = candidate
            if tab_type in candidate["types"]:
                assigned_group = candidate
        if group == None:
            group = assigned_group
        closable = group["closable"] if group != None else False
        panels = _panels(state)
        caption = ""
        for plugin in types:
            if plugin.get("open") and kinds.get(plugin["id"], True):
                shortcuts = _bind(shortcuts, plugin["open"], ["open_tab", plugin["id"]])
            if state["tab"] == "extension" and state["type"] == plugin["id"]:
                panels = list(plugin.get("panels", ["native"] if plugin.get("native") else ["label"]))
                caption = plugin.get("label", plugin["title"])
                if type(plugin.get("closable", True)) != "bool":
                    fail("tab type closable must be a boolean")
                if not plugin.get("closable", True):
                    closable = False
                if plugin.get("close"):
                    shortcuts = _bind(shortcuts, plugin["close"], ["close_tab"])
                if plugin.get("invoke"):
                    shortcuts = _bind(shortcuts, plugin["invoke"], ["invoke_service"])
        if state["tab"] == "extension" and panels == ["transcript"]:
            panels = ["label"]
            caption = "This tab type is no longer registered."
            if group == None:
                closable = True
        account_button = ""
        model_button = ""
        offer = state.get("limit_offer")
        # A choice made (waiting: the server has not applied it yet) closes the card at once and gives the prompt back
        # (Glenn, 2026-12-03: "There should not be things where we sit and wait for a RTT before closing a dialog on
        # some input."): what is sent meanwhile goes once the choice lands (FrameHost afterChoice_).
        if state["tab"] == "ai" and offer and not offer["waiting"]:
            panels = ["transcript", "limit_choice"]
            account = offer["account"]
            model = offer["model"]
            model_name = "Opus" if model == "opus" else model
            if not offer["connected"]:
                caption = "Reconnecting to resume the Fable choice…"
            else:
                if account and model:
                    caption = "Out of Fable. Switch to another account or drop to " + model_name + "?"
                elif account:
                    caption = "Out of Fable. Switch to another account?"
                elif model:
                    caption = "Out of Fable. Drop to " + model_name + "?"
                else:
                    caption = "Out of Fable. No other account or model is available."
                keys = config.get("limit_choice_keys", {})
                # The buttons name their keys as the help sheet does, as this platform's keyboard prints them.
                keys_help = _help_config(config, state.get("platform", "macos"))
                if account:
                    chord = keys.get("account", "Command+Shift+A")
                    account_button = "Switch to " + account + "  " + _chord_label(chord, keys_help["key_names"], keys_help["pc"])
                    if not state.get("account_picker_open"):
                        shortcuts = _bind(shortcuts, chord, ["resolve_limit", "account"])
                if model:
                    chord = keys.get("model", "Command+Shift+O")
                    model_button = "Use " + model_name + "  " + _chord_label(chord, keys_help["key_names"], keys_help["pc"])
                    if not state.get("account_picker_open"):
                        shortcuts = _bind(shortcuts, chord, ["resolve_limit", "model"])
        if config.get("centered_account_menu", False) and state.get("needs_sign_in") and "account" in panels:
            shortcuts = _bind(shortcuts, "Escape", ["account_picker", "cancel"])
        if state.get("account_picker_open", False):
            if config.get("centered_account_menu", False):
                panels = ["transcript", "account", "prompt"]
            for chord, command in config.get("account_picker_keys", {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"}).items():
                shortcuts = _bind(shortcuts, chord, ["account_picker", command])
        window = {
            "sounds": config.get("sounds", {}),
            "ui_style": config.get("ui_style", {}),
            "ui_colors": config.get("ui_colors", {}),
            "ui_palette": config.get("ui_palette", {}),
            "ui_text": config.get("ui_text", {}),
            "ui_keys": _ui_keys(config, state.get("platform", "macos")),
            "ui_flags": config.get("ui_flags", {}),
            "ui_fonts": config.get("ui_fonts", {}),
            "ui_scroll": config.get("ui_scroll", {}),
            "clock_text": _clock(state, config),
            "clock": config.get("clock", {}),

            "message_card": config.get("message_card", {"fill":"#303030", "ink":"#ffffff", "email_ink":"#477fba", "text_size":34, "radius":20}),
            "transcript_style": _transcript_style(config),
            "centered_account_menu": config.get("centered_account_menu", False),
            "sign_in_on_select": config.get("sign_in_on_select", False),
            "account_auto_label": config.get("account_auto_label", "auto"),
            "show_tabs": config.get("show_tabs", True),
            "reorder_tabs": config.get("reorder_tabs", True),
            "prompt_command": False,
            "prompt_style": _prompt_style(config),
            "tab_style": config.get("tab_style", {}),
            "notification_quiet_ais": config.get("notification_quiet_ais", []),
            "hide_when_apps_open": config.get("hide_when_apps_open", ["com.blacktree.Quicksilver"]),
            "account_menu": _account_menu(config),
            "modals": _modals(config),
            "overlay_opacity": config.get("overlay_opacity", 1),  # fully opaque (Glenn, 2026-12-04: "100% opacity the end. go.")
            "tab_groups": groups,
            "hidden_tab_groups": hidden.keys(),
            "show_terminals": terminals,
            "closable": closable,
            "shortcuts": shortcuts,
            "panels": panels,
            "tab_types": types,
            "label": caption,
            "limit_account_label": account_button,
            "limit_model_label": model_button,
        }
        words = state.get("ui", {}).get("draft", "").split()
        # A Nexus command (_COMMANDS) runs in every state, out of credits and signed out too: the account reminder's
        # Enter (client/accounts.star) and the window's sign-in leave it to the prompt, and it never goes to the AI.
        window["prompt_command"] = _nexus_command(state.get("ui", {}).get("draft", ""), config)
        # This answer reads a draft whose first character is neither "/" nor whitespace only as "not empty" (every use
        # of ui.draft below looks for a command at its start), so the window asks again for a keystroke into such a
        # draft only when it starts or stops being one: typing never waits on these rules (Glenn, 2026-12-02: "every
        # effect and sound should be triggered *immediately*"). A fork that reads more of the draft leaves it out.
        window["draft_commands_only"] = all([c.startswith("/") for c in config.get("prompt_commands", _NEXUS_COMMANDS)])
        tabs = state.get("ui", {}).get("tabs", [])
        if config.get("centered_account_menu", False) or config.get("tab_labels"):
            window["tab_titles"] = _titles(tabs, config)
        if config.get("centered_account_menu", False):
            window = account_window(window, state, config)
        if state["tab"] == "ai" and state["prompt_open"]:
            ui = state.get("ui", {})
            draft = ui.get("draft", "")
            catalog = ui.get("catalog", {})
            models = catalog.get("models", {})
            order = [m for m in catalog.get("order", models.keys()) if m in models and m != "default"]
            model = ui.get("model")
            if not model or model == "default":
                model = order[0] if order else ""
            efforts = models.get(model, [])
            kind = ui.get("choice_kind", "")
            lists = {"model": order, "effort": efforts}
            if not kind and len(words) == 1 and words[0] in ["/model", "/effort"] and not window.get("account_items") and not state.get("account_picker_open"):
                for chord in _send_chords(config):     # a slash command runs on each send key (_slash_command)
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_action", "picker:" + words[0][1:]])
            # One selector for every choice list: the model and effort pickers and Command-L's Load (Glenn, 2026-12-05:
            # "It should just be a standard selection dialog, like with models, and for the current AI only"; "it should
            # scroll and wrap around"; "up/down"). Plain Up and Down move the highlight, wrapping at the ends
            # (ui_flags.selector_wrap); the window scrolls past message_card.visible_rows.
            if kind in lists or kind == "load":
                text = config.get("ui_text", {})
                wrap = config.get("ui_flags", {}).get("selector_wrap", True)
                if kind == "load":
                    # The tab's AI's archived sessions, newest first, by name alone. The empty line only when the list is
                    # known to be empty; a server that could not answer shows nothing more (the window logs it).
                    sessions = ui.get("archived", [])
                    values = [row["id"] for row in sessions]
                    texts = [row["label"] for row in sessions]
                    selected = ui.get("choice_value")
                    index = values.index(selected) if selected in values else 0
                    items = [{"text": text.get("load_title", "Load Session")}]
                    if not values and ui.get("archived_end", False) and not ui.get("archived_failed", False):
                        items.append({"text": text.get("load_empty", "No archived sessions")})
                    # Wrapping past the end waits for the whole list: until then Down stops at the last row held.
                    wrap = wrap and ui.get("archived_end", False)
                else:
                    values = lists[kind]
                    current_effort = ui.get("effort") or catalog.get("default_efforts", {}).get(model)
                    selected = ui.get("choice_value") or (model if kind == "model" else current_effort)
                    index = values.index(selected) if selected in values else 0
                    targets = catalog.get("resolved", {}) if kind == "model" else {}
                    # A model's label, where the harness gives one ("fable (1M)" beside "fable (standard)"), stands for
                    # its name: "fable (1M) → claude-fable-5-2".
                    names = catalog.get("labels", {}) if kind == "model" else {}
                    texts = []
                    for value in values:
                        target = targets.get(value)
                        name = names.get(value) or value
                        texts.append(name + (" → " + target if target and target != name else ""))
                    items = [{"text": "Model" if kind == "model" else "Effort"}]
                    if not values:
                        items.append({"text": "No choices reported yet"})
                for i, value in enumerate(values):
                    items.append({"text": texts[i], "action": "choose:" + value, "selected": i == index})
                window["account_items"] = items
                window["panels"] = ["transcript", "account", "prompt"]
                window["shortcuts"] = [b for b in window["shortcuts"] if b[1] == "select_tab"]
                keys = {"Escape": "picker:close"}
                # The picker's own key steps to its next choice, wrapping; the other picker's key changes to it.
                if kind != "load":
                    for chord, other in config.get("model_effort_keys", _MODEL_EFFORT_KEYS).items():
                        if other == kind and values:
                            keys[chord] = "point:" + values[(index+1) % len(values)]
                        elif other in ["model", "effort"]:
                            keys[chord] = "picker:" + other
                if values:
                    n = len(values)
                    up = values[(index-1) % n] if wrap or index > 0 else values[index]
                    down = values[(index+1) % n] if wrap or index + 1 < n else values[index]
                    keys.update({"ArrowUp": "point:" + up, "ArrowDown": "point:" + down, "Enter": "choose:" + values[index]})
                for chord, operation in keys.items():
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_action", operation])
            # Tab completes an account's email after /account from this AI's linked accounts, the /account card's rows
            # in server order (ui.login_accounts, src/view.cpp).
            accounts = ui.get("login_accounts", [])
            completions = [("/model ", order), ("/effort ", efforts),
                           ("/account ", accounts)]
            if len(words) >= 2 and words[0] == "/model" and words[1] in models:
                completions.append(("/model " + words[1] + " ", models[words[1]]))
            for command, choices in completions:
                if draft.startswith(command) and choices:
                    value = draft[len(command):]
                    matches = [v for v in choices if v.startswith(value)]
                    if value in choices:
                        next_value = choices[(choices.index(value) + 1) % len(choices)]
                    elif matches:
                        next_value = matches[0]
                    else:
                        continue
                    window["shortcuts"] = _bind(window["shortcuts"], "Tab", ["replace_draft", command + next_value])
        # On an AI's tab the close key (Command-W) archives the session it shows, after the window asks with the
        # archive_session modal (_modals; AGENTS.md "Sessions"). With the AI's last live session the window does what
        # close_tab did there before, unchanged (view.cpp ArchiveSession).
        if state["tab"] == "ai":
            for chord, action in config.get("window_keys", _WINDOW_KEYS).items():
                if action == "close_tab":
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["archive_session"])
                elif action == "archived_sessions":
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["archived_sessions"])
        if state["tab"] == "ai" and state["prompt_open"]:
            for chord, direction in config.get("transcript_scroll_keys", {
                    "Command+Option+ArrowUp": "top", "Command+Option+ArrowDown": "bottom",
                    "Control+ArrowUp": "top", "Control+ArrowDown": "bottom",
                    "PageUp": "page_up", "PageDown": "page_down"}).items():
                if not any([b[0] == chord and b[1] in ["account_picker", "account_action", "account_command"] for b in window["shortcuts"]]):
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["scroll_transcript", direction])
        # The account commands typed in the prompt run as Nexus's own, never as a prompt to the AI (Glenn, 2026-12-01:
        # "/switch glenn.fiedler@gmail.com" went to the AI). Only an open picker owns Enter over them; the sign-in
        # reminder's card does not (_COMMANDS: a Nexus command runs signed out too), so they bind with the card up.
        if state["tab"] == "ai" and state["prompt_open"] and not state.get("account_picker_open") and not state.get("ui", {}).get("choice_kind"):
            command = state.get("ui", {}).get("draft", "").strip()
            # Words after it are the window's too: /account <email or name> switches to that account, signing in to it
            # first when it is signed out (src/view.cpp AccountMenu, FrameHost::startLogin); /account alone opens the
            # card of every linked account.
            verb = command.split()[:1]
            if verb == ["/account"]:
                for chord in _send_chords(config):     # a slash command runs on each send key (_slash_command)
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_menu", "select"])
        if state["tab"] == "ai" and state["prompt_open"] and not state.get("account_picker_open") and not window.get("account_items") and not state.get("ui", {}).get("choice_kind"):
            ui = state.get("ui", {})
            saved = ui.get("signed_in_accounts", [])
            current = ui.get("current", "")
            # A key for the previous or next account is bound by no one but the person (account_switch_keys, empty
            # in the shipped config: Glenn, 2026-12-02, "I want to remove the fast up/down switching. It's too easy for
            # a casual user to accidentally do it, unintended."). Whatever is bound acts only on an empty prompt: with
            # any text in the draft the keys are the text's, whatever has the focus (an AI message clicked left the
            # prompt "output focused" with its draft, and plain Up/Down then switched the account mid-edit).
            if saved and not ui.get("draft"):
                for chord, step in config.get("account_switch_keys", {}).items():
                    if step in [-1, 1]:
                        index = (saved.index(current) + step) % len(saved) if current in saved else (0 if step > 0 else -1)
                        if saved[index] != current:
                            window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_action", "switch:" + saved[index]])
            # A focused AI selection owns its keys over the draft's: Enter quotes it into the prompt even while the
            # draft holds /account, and its Shift+Up/Down are not the plain Up/Down of account switching.
            if ui.get("ai_selection"):
                for chord, op in config.get("output_selection_keys", _OUTPUT_SELECTION_KEYS).items():
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["output_selection", op])
            for chord in config.get("clear_draft_keys", ["Command+Backspace", "Command+Delete"]):
                window["shortcuts"] = _bind(window["shortcuts"], chord, ["clear_composer"])
            for chord in config.get("copy_message_keys", _COPY_MESSAGE_KEYS):
                window["shortcuts"] = _bind(window["shortcuts"], chord, ["copy_message"])
            # The find bar over this tab's transcript. While it is open its keys come last, so they win: Enter and
            # Shift+Enter step through the matches instead of holding or sending, Escape closes the bar before it
            # hides the overlay, and plain Up/Down stay out of account switching.
            for chord, op in config.get("find_keys", _FIND_KEYS).items():
                if op == "open" or ui.get("find_open"):
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["find", op])
            if ui.get("find_open"):
                window["shortcuts"] = [b for b in window["shortcuts"] if b[1] != "account_action" or not b[2].startswith("switch:")]
                for chord, op in config.get("find_bar_keys", _FIND_BAR_KEYS).items():
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["find", op])
                if "transcript" in window["panels"]:
                    at = window["panels"].index("transcript")
                    window["panels"] = window["panels"][:at] + ["find"] + window["panels"][at:]
        if state["tab"] == "ai" and state.get("needs_sign_in"):
            if state.get("ui", {}).get("help_visible") and state.get("ui", {}).get("dismissed") and not state.get("account_picker_open"):
                window["panels"] = ["transcript", "prompt"]
                window["account_items"] = []
        if state["tab"] == "ai" and state.get("ui", {}).get("goal_active"):
            for chord in config.get("clear_draft_keys", ["Command+Backspace", "Command+Delete"]):
                window["shortcuts"] = _bind(window["shortcuts"], chord, ["clear_composer"])
        if state.get("ui", {}).get("idiom") == "phone":
            window = _phone(window, state, config)
        # A binding runs once for each press of its key: a held key's repeats run nothing (Glenn, 2026-12-04: "it really
        # should be keyed only on PRESS"; a held Command-H flickered hide mode). Tab switching is an exception ("for
        # tab switching, it's OK to let them race"): the chords listed here run again at each repeat of a held key. A
        # fork replaces the list with repeating_keys in its config; by default it is every chord that selects a tab.
        # Command-Up and Down, which open the session menu and move its light, are press-only: one step a press.
        window["repeating_keys"] = config.get("repeating_keys", [b[0] for b in window["shortcuts"] if b[1] == "select_tab"])
        window["session_menu_passes"] = config.get("session_menu_passes", _SESSION_MENU_PASSES)
        # How long a terminal Command-W closed keeps its shell, for Command-Shift-T to bring it back; 0 ends it at once,
        # as before (src/terminal_undo.h; Rex holds a closed block for at most 600 s, its undoable_for_secs).
        window["terminal_undo_close_seconds"] = config.get("terminal_undo_close_seconds", 600)
        # How many of those are kept at once; a close past it ends the oldest kept shell. 0 keeps none.
        window["terminal_undo_close_kept"] = config.get("terminal_undo_close_kept", 16)
        return window
    if event == "prompt_key":
        # A slash command runs the same on every send key: Command-Enter and Command-Shift-Enter on one are Enter
        # (_slash_command). Every row below then sees Enter, the one place this is decided.
        if state["key"] in _PROMPT_SEND_KEYS and _slash_command(state["text"], config):
            state = dict(state)
            state["key"] = "Enter"
        # Words after a window command do the obvious thing where there is one (/help anything opens help, /stop
        # anything stops), and otherwise one short line says what is wrong with them; a window command is never sent
        # (Glenn, 2026-12-01: "Please do not show me noise like this", of a generic line saying it was not sent).
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/help"]:
            return [{"op": "help"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/restart":
            return [{"op": "restart"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/restart"]:
            return [{"op": "notice", "text": "/restart takes nothing after it. It restarts this window only, never the server or any AI's session."}]
        if state["key"] in ["Enter", "Command+Enter"] and " ".join(state["text"].split()) in ["/quiet", "/quiet on", "/quiet off", "/loud"]:
            return [{"op": "loud" if " ".join(state["text"].split()) in ["/quiet off", "/loud"] else "quiet"}]
        # /stop all is the blank slate of the AI, every session of it, not only the one the tab shows: every turn
        # ended, its queue, self-wakes and declarations dropped (Glenn, 2026-12-09: "I expect the same blank slate
        # after all tabs are closed"; the server's Hub::blankSlate). Plain /stop stops the shown session, its queue kept.
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split() == ["/stop", "all"]:
            return [{"op": "stop_all"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/stop"]:
            return [{"op": "stop"}]
        # /load is Command-L typed (Glenn, 2026-12-05: "/load is a nexus feature", "cmd-L and /load are the same!"):
        # the same Load modal, never sent to the AI.
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/load":
            return [{"op": "load"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/quit":
            return [{"op": "quit"}]
        # /new is Command-N typed, and the words after it, if any, name the new session as /name does (Glenn,
        # 2026-12-08); /terminal is Command-T typed. Neither is ever sent to the AI.
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/new"]:
            name = " ".join(state["text"].split()[1:])
            return [{"op": "new_session", "text": name}] if name else [{"op": "new_session"}]
        # /merge merges every session of the tab's AI into one (docs/merge.md): the window sends it to the server and
        # shows the merged session as soon as the server makes it, as Command-N shows its new one. It never asks.
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/merge"]:
            if len(state["text"].split()) != 1:
                return [{"op": "notice", "text": "Use /merge on its own: it merges every session of this AI into one."}]
            return [{"op": "merge"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/terminal":
            if not config.get("tab_kinds", {}).get("terminal", True):
                return [{"op": "notice", "text": "Terminal tabs are turned off on this machine."}]
            return [{"op": "open_terminal"}]
        # /close closes the session the tab shows at once, never asking (Glenn, 2026-12-08: "please add /close which
        # means close the current AI tab session. When done this way there is no confirm dialog. When you are on the
        # last session for that AI tab, /close becomes /clear OK?"): Command-W's close without its question, and on the
        # AI's last session what /clear does (src/view.cpp closeShownSession).
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/close":
            return [{"op": "close"}]
        # /close all closes every session of the tab's AI, archived, and leaves one fresh session in the tab (docs/merge.md;
        # Glenn, 2026-12-08): sent to the server, the tab showing the fresh one once made. It never asks.
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split() == ["/close", "all"]:
            return [{"op": "close_all"}]
        close = _close_words(config)
        if state["key"] == "Enter" and state["text"].strip() == close["confirm"]:
            return [{"op": "close_session"}]
        if state["key"] == "Enter" and state.get("signed_out") and state["text"].strip() == "/clear":
            return [{"op": "clear_local"}]
        if state["text"] == "/logout":
            if state["key"] == "Enter":
                return [{"op": "sign_out"}]
            return [{"op": "notice", "text": "Press Enter to log out of the selected account."}]
        # A command the window answers (_COMMANDS) that nothing above or its key took is the window's, never a prompt
        # (Glenn, 2026-12-01: "/switch glenn.fiedler@gmail.com" went to the AI): it is not sent, the draft stays, and
        # one short line says what is wrong with it.
        words = state["text"].split()
        if state["key"] in ["Enter", "Command+Enter"] and words and words[0] in _REMOVED_COMMANDS:
            return [{"op": "notice", "text": _REMOVED_COMMANDS[words[0]]}]
        if (state["key"] in ["Enter", "Command+Enter"] and words and
                _COMMANDS.get(words[0], ("", False))[0] == "window"):
            return [{"op": "notice", "text": _command_problem(words)}]
        # An empty Enter while the AI works, nothing held (Glenn, 2026-12-02: "When I press enter, and messages are
        # queued up in the bubble with the orange dashed outline. send them." ... "if the ai is busy, and hasn't read
        # the stuff i have sent to it." ... "enter again, NUDGES IT"). With prompts sent and still unread on the
        # server: the interrupt, the take (the server stops the turn and opens the next with every queued prompt),
        # with the nudge's sound and the scanner's flash. With nothing unread: "If there is NOTHING to interrupt the
        # AI for. play the fucking sound and thing and make it cosmetic. but doen't interrupt the AI": the nudge only,
        # nothing sent, every press. Something held: the release below sends it (the orange dashed bubble), no more.
        # LOCKED (AGENTS.md, Stopping). Glenn, 2026-12-02: "the interrupt sound and fx (knight rider) on the actual
        # nudge." "(and cosmetic, if notihng to interrupt... ai is not working)" "(or nothing that the interrupt would
        # advance the AI too...)": idle, or working with nothing sent and unread, the nudge is cosmetic.
        # A full send also takes bubbles already on the link or waiting on the server.
        # The server checks its open turn and queue together when the take arrives.
        if state["key"] == "Command+Enter" and not state["text"].strip() and not state.get("held", False):
            if state.get("queued", 0) > 0:
                return [{"op": "nudge"}, {"op": "take_queue"}]
            return [{"op": "nudge"}]
        if state["key"] == "Enter" and not state["text"].strip() and not state.get("held", False):
            if state.get("busy", False) and state.get("queued", 0) > 0:
                return [{"op": "nudge"}, {"op": "take_queue"}]
            return [{"op": "nudge"}]
        # A Nexus command runs directly (_nexus_command); every other text, "/" first or not, takes the table's rows.
        if config.get("hold_on_enter", False) and not _nexus_command(state["text"], config):
            # The full send (Glenn, 2026-12-02: "if i have a bubble, and I go cmd-enter, that's a "full send" which is
            # send the queue + interrupt (one step)"): while the AI works, Command-Enter sends the bubble and
            # interrupts for it, with the nudge; idle, there is nothing to interrupt, and it is a send.
            # No queue (nothing held): Command-Enter is an ordinary send (Glenn, 2026-12-02: "when i go cmd-enter, but
            # there is no *queue*, that does not mean a "full send". it just means send normally").
            # The force full send (Glenn, 2026-12-02: "if i have no queued bubbles and i go cmd-shift-enter, that is
            # force full send"): while the AI works, the typed prompt (and any queued bubble) is sent and interrupts, one
            # press, with the nudge; idle, a send.
            # Both always play the nudge's sound and knight rider; the interrupt goes with them while the AI works, and
            # with nothing to interrupt they are cosmetic (Glenn, 2026-12-02: "If there is NOTHING to interrupt the AI
            # for. play the fucking sound and thing and make it cosmetic."; "i did a full send on a queue of 3 bubbles.
            # no nudge. no interrupt sound."). There is no silent full send.
            full_send = state["key"] == "Command+Enter" and (state.get("held", False) or state.get("queued", 0) > 0)
            if full_send or state["key"] == "Command+Shift+Enter":
                if full_send or state.get("busy", False):
                    return [{"op": "nudge"}, {"op": "interrupt"}, {"op": "release"}]
                return [{"op": "nudge"}, {"op": "release"}]
            if state["key"] == "Command+Enter" or (state["key"] == "Enter" and not state["text"].strip()):
                return [{"op": "release"}]
            if state["key"] == "Enter":
                return [{"op": "hold"}]
        if state["key"] == "Enter":
            return [{"op": "send"}]
        if state["key"] == "Command+Enter":
            return [{"op": "queue"}]
    return []
