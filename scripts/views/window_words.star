"""The window's words, but for the ones another view owns: change one here and it is on the screen at the next event.

The captions a person's layer can reword one by one (ui_text) are in theme.star, V1_LAYER_DEFAULTS, beside the check
that reads them; `words(config)` and `say(config, name, ...)` are how a view reads any of them. The rest are here: the
command lines of /help, the one short line a command that cannot run answers with, /help's key rows, the pickers and
the out-of-credits card. v1.0.80: policy/rules/config.json ui_text and policy/rules/client/window.star, word for word.
"""

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

def words(config):
    """Every ui_text caption, the person's over the shipped (`config` is window_config.star client_config)."""
    return config.get("ui_text", {})

def fill(template, **values):
    """The template with its {placeholders} filled. A value is never read as a template itself."""
    out = []
    for i, part in enumerate(template.split("{")):
        at = part.find("}")
        if i > 0 and at >= 0 and part[:at] in values:
            out.append(str(values[part[:at]]) + part[at + 1:])
        else:
            out.append(("{" if i > 0 else "") + part)
    return "".join(out)

def say(config, name, **values):
    """One ui_text caption, filled."""
    return fill(words(config).get(name, ""), **values)

# What each slash command does, one idea a row: the forms typed (each drawn as a key), the command they belong to, and
# a short plain line, verb first. The layer adds or rewords a row with command_help ({"<form>": "<what it does>"}).
COMMAND_HELP = [
    (["/clear"], "/clear", "Clear conversation"),
    (["/compact"], "/compact", "Compact conversation"),
    (["/merge"], "/merge", "Merge sessions"),
    (["/goal <text>"], "/goal", "Set goal"),
    (["/goal"], "/goal", "Show goal"),
    (["/goal clear"], "/goal", "Clear goal"),
    (["/name <words>"], "/name", "Name session"),
    (["/stop"], "/stop", "Stop AI"),
    (["/load"], "/load", "Load session"),
    (["/new <name>"], "/new", "New session"),
    (["/terminal"], "/terminal", "New terminal"),
    (["/model <model> <effort>"], "/model", "Switch model"),
    (["/effort <level>"], "/effort", "Set effort"),
    (["/account <email>"], "/account", "Switch account"),
    (["/logout"], "/logout", "Log out"),
    (["/update"], "/update", "Update all harnesses"),
    (["/usage"], "/usage", "Show usage"),
    (["/agents"], "/agents", "Show agents"),
    (["/info"], "/info", "Show info"),
    (["/help"], "/help", "Show help"),
    (["/quiet"], "/quiet", "Mute sounds"),
    (["/loud"], "/loud", "Unmute sounds"),
    # The owner, 2026-12-11 and 12: /restart restarts the AI of the tab, and /restart window this window (v1.0.80's
    # /restart was the window's).
    (["/restart"], "/restart", "Restart AI"),
    (["/restart window"], "/restart", "Restart window"),
    (["/close"], "/close", "Close session"),
    (["/close all"], "/close", "Close all sessions"),
    (["/quit"], "/quit", "Quit window"),
]

# Commands that work when typed and are not on the sheet, and forms of one that are not.
UNLISTED_COMMANDS = ["/secrets", "/signin"]
UNLISTED_FORMS = ["/goal", "/restart window"]

# Commands taken out, and what a person who types one is told. None is ever sent to the AI.
REMOVED_COMMANDS = {
    "/select": "Use /account <email>.",
    "/switch": "Use /account <email>.",
    "/login": "Use /account <email>.",
}

# What would buy usage or change a plan, in any case, whatever follows: the server answers that nexus does neither
# (workspace.star). In sync with DriverSessionManager::submit_user_command.
PURCHASE_COMMANDS = ["/upgrade", "/extra-usage", "/buy", "/billing", "/subscribe", "/purchase", "/top-up", "/topup"]

# What is wrong with the words after a window command; never that it was a command.
COMMAND_PROBLEMS = {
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
ACCOUNT_PICKER_OPEN = "Close the open picker first, then press Enter on {command}."
TAKES_NOTHING = "{command} takes nothing after it."
RESTART_TAKES_NOTHING = "Use /restart on its own to restart this AI's driver, or /restart window to restart this window."
RESTART_FAILED = "Restart failed: {why}. This window keeps running."
RESTART_FAILED_WHY = {
    "not_started": "the new window could not be started",
    "ended": "the new window ended before it was up",
    "late": "the new window was not up in time",
    "unsaved": "this window could not save what it holds",
}
MERGE_TAKES_NOTHING = "Use /merge on its own: it merges every session of this AI into one."
LOGOUT_NEEDS_ENTER = "Press Enter to log out of the selected account."
LOGOUT_NO_ACCOUNT = "The server has not confirmed a selected account for this conversation."

# The draft that closes the session with a final close; the layer rewords it with close_session.
CLOSE_CONFIRM = "/close confirm"

# /account with a name that is none of the AI's accounts, and those it has.
NO_SUCH_ACCOUNT = "No account {name} here. {known}"
ACCOUNTS_KNOWN = "Accounts: {names}"
ACCOUNTS_NONE = "This AI has no accounts."

# What the person asked of the server from a picker, or typed, and it was not done.
ACT_NEEDS_SERVER = "Reconnect to the nexus server first: nothing was changed."
ACT_REFUSED = {
    "session.load": "The session was not loaded: {reason}",
    "session.set_account": "The account was not changed: {reason}",
    "": "That was not done: {reason}",
}

# The model and effort pickers.
PICKER_TITLES = {"model": "Model", "effort": "Effort"}
PICKER_EMPTY = "No choices reported yet"

# The questions the window asks, which Enter answers and Escape leaves; {fields} are the window's.
ARCHIVE_SESSION = "Archive {session}?"
CLEAR_SESSION = "Clear {session}?"
SIGN_OUT = "{sign_out} of {account}?"
SECRET_ASK = "{ask}"
VAULT_TITLE = "{account}: {what}"
VAULT_WHY = "{why}"

# The out-of-credits offer.
LIMIT_MODEL_NAMES = {"opus": "Opus"}
LIMIT_RECONNECTING = "Reconnecting to resume the Fable choice…"
LIMIT_ACCOUNT_OR_MODEL = "Out of Fable. Switch to another account or drop to {model}?"
LIMIT_ACCOUNT = "Out of Fable. Switch to another account?"
LIMIT_MODEL = "Out of Fable. Drop to {model}?"
LIMIT_NOTHING = "Out of Fable. No other account or model is available."
LIMIT_ACCOUNT_BUTTON = "Switch to {account}  {key}"
LIMIT_MODEL_BUTTON = "Use {model}  {key}"

TAB_TYPE_GONE = "This tab type is no longer registered."

# The phone's list, after its tabs.
PHONE_NEW_TERMINAL = "New terminal"
PHONE_HIDE_MODE = "Hide mode"

# /help. A row of a key says what the key does; its keys come from the live bindings (window_help.star).
HELP_TITLE = "nexus help"
HELP_VERSION = "nexus v{version}"
HELP_CLOSE = "Close"
HELP_MORE = "More"
HELP_INTRO = "Type to talk to this tab's AI: {keys}"
HELP_INTRO_HOLD = "{submit} queues, {send} sends."
HELP_INTRO_SEND = "{send} sends."
HELP_ROWS = {
    "send_queue": "Send queue",
    "force_send": "Force full send",
    "hold": "Add prompt to queue",
    "send_prompt": "Send prompt",
    "stop": "Stop AI",
    "escape": "Close menu or hide nexus",
    "overlay": "Show or hide nexus",
    "model": "Choose model",
    "effort": "Choose effort",
    "account_switch": "Switch account (empty prompt)",
    "picker": "Move, pick or close menu",
    "complete": "Complete model or effort",
    "limit_account": "At limit: other account",
    "limit_model": "At limit: other model",
    "account_shortcut": "Account: {command}",
    "account_picker_shortcut": "Account menu: {command}",
    "tab_select": "Go to tab 1 to {count}",
    "tab_select_few": "Go to tab by number",
    "tab_step": "Previous or next tab",
    "session_new": "New session with this AI",
    "session_step": "Session menu: previous or next",
    "terminal_open": "Open terminal",
    "tab_close": "Close terminal",
    "terminal_reopen": "Reopen terminal",
    "session_archive": "Archive session",
    "session_load": "Load session",
    "tab_move": "Move tab left or right",
    "dashboard_reload": "Reload dashboard",
    "tab_type_open": "Open {title}",
    "tab_type_close": "Close {title}",
    "tab_type_invoke": "Run {title}",
    "scroll_page": "Scroll page",
    "scroll_top": "Go to oldest",
    "scroll_bottom": "Go to newest",
    "hide_mode": "Hide or show AI chatter",
    "quote_click": "Quote in prompt",
    "select_message": "Select message",
    "quote_selected": "Quote or drop selection",
    "copy_message": "Copy message",
    "find_open": "Find in conversation",
    "find_next": "Next match",
    "find_previous": "Previous match",
    "find_bar_step": "In find: next or previous",
    "find_bar_close": "Close find",
    "newline": "New line",
    "prompt_history": "Prompt history (empty prompt)",
    "clear_draft": "Clear prompt, queue and attachments",
    "select_edge": "Select to start or end",
    "word_move": "Move by word",
    "word_delete": "Delete word",
    "line_move": "Move up or down",
    "clipboard": "Copy, cut or paste",
    "remove_attachment": "Remove attachment",
    "zoom_in": "Larger text",
    "zoom_out": "Smaller text",
    "hide_app": "Hide nexus (keeps running)",
}
DOUBLE_CLICK = "double-click"

# The control under the selected AI's title, where the accounts are not a card (v1.0.80: src/frame_host.cpp
# accountCaption), and the button after the last tab.
ACCOUNT_NAMED = "Account · {account}"
ACCOUNT_AUTO = "Account · {auto}"
ACCOUNT_AUTO_NAMED = "Account · {auto} ({account})"
ACCOUNT_NONE = "Account · None"
NEW_TERMINAL_BUTTON = "+"

# How a chord reads, part by part, as a Mac keyboard prints it: a modifier by its symbol, any other key by the word on
# it, arrows as arrows. A Mac's delete is Backspace, and forward delete has no key of its own, so both read "delete".
HELP_KEY_NAMES = {
    "Command": "⌘", "Shift": "⇧", "Control": "⌃", "Alt": "⌥", "Option": "⌥", "Super": "◆",
    "Enter": "return", "Escape": "esc", "Tab": "tab", "Backspace": "delete", "Delete": "delete", "Space": "space",
    "ArrowUp": "↑", "ArrowDown": "↓", "ArrowLeft": "←", "ArrowRight": "→",
    "PageUp": "page up", "PageDown": "page down", "Home": "home", "End": "end", "Insert": "insert", "Help": "help",
    "Clear": "clear", "ContextMenu": "menu",
    "Backquote": "`", "-": "−",
}

# The same as a PC keyboard prints it, by key position: Command is Alt there and Option the Windows (Super) key.
HELP_KEY_NAMES_PC = {
    "Command": "Alt", "Shift": "Shift", "Control": "Ctrl", "Alt": "Alt", "Option": "Super", "Super": "Super",
    "Enter": "Enter", "Escape": "Esc", "Tab": "Tab", "Backspace": "Backspace", "Delete": "Del", "Space": "Space",
    "ArrowUp": "↑", "ArrowDown": "↓", "ArrowLeft": "←", "ArrowRight": "→",
    "PageUp": "PgUp", "PageDown": "PgDn", "Home": "Home", "End": "End", "Insert": "Ins", "Help": "Help",
    "Clear": "Clear", "ContextMenu": "Menu",
    "Backquote": "`", "-": "−",
}

HELP_PC_SHIFTED = {"?": "/", "+": "="}

def restart_failed(why):
    """The window's restart did not come off, and the window stays."""
    return fill(RESTART_FAILED, why = RESTART_FAILED_WHY.get(why, why))

def test_restart_failed():
    if restart_failed("late") != "Restart failed: the new window was not up in time. This window keeps running.":
        fail(restart_failed("late"))

def test_say_fills_placeholders_once():
    config = {"ui_text": {"x": "{a} of {b}, {c}"}}
    if say(config, "x", a = "{b}", b = 2) != "{b} of 2, {c}":
        fail("say: " + say(config, "x", a = "{b}", b = 2))
