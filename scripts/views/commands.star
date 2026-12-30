"""The window's command table: what each slash command is, and what a send key in the prompt does.

prompt_key(state, config) is the whole of it: the prompting and sending table (docs/ui-configuration.md, "Prompt
controls") is LOCKED, and only the owner changes a row. v1.0.80: policy/rules/client/window.star, prompt_key and
_COMMANDS. The words are in window_words.star.
"""

load(
    "scripts/views/window_words.star",
    "ACCOUNT_PICKER_OPEN",
    "CLOSE_CONFIRM",
    "COMMAND_HELP",
    "COMMAND_PROBLEMS",
    "LOGOUT_NEEDS_ENTER",
    "LOGOUT_NO_ACCOUNT",
    "MERGE_TAKES_NOTHING",
    "PURCHASE_COMMANDS",
    "REMOVED_COMMANDS",
    "RESTART_TAKES_NOTHING",
    "TAKES_NOTHING",
    "say",
    "UNLISTED_COMMANDS",
    "UNLISTED_FORMS",
    "fill",
)

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# Every nexus slash command: where it is answered ("window" here, "server" by the server, which the window sends the
# person's text to), and whether it needs the model. One that needs none runs in every state (out of credits, signed
# out, mid-turn), is never held or queued, and never reaches the AI as a prompt. A line starting with "/" that is not
# here is a prompt like any other.
COMMANDS = {
    "/help": ("window", False),
    "/info": ("server", False),
    "/update": ("server", False),
    "/usage": ("server", False),
    "/agents": ("server", False),
    "/account": ("window", False),
    "/logout": ("window", False),
    "/signin": ("server", False),
    "/model": ("server", False),
    "/effort": ("server", False),
    "/goal": ("server", False),
    "/name": ("server", False),
    "/compact": ("server", False),
    "/merge": ("window", False),
    "/clear": ("server", False),
    "/quiet": ("window", False),
    "/loud": ("window", False),
    "/secrets": ("window", False),
    "/stop": ("window", False),
    "/load": ("window", False),
    "/new": ("window", False),
    "/terminal": ("window", False),
    "/close": ("window", False),
    "/restart": ("window", False),
    "/quit": ("window", False),
}

NEXUS_COMMANDS = [name for name, (_, needs_model) in COMMANDS.items() if not needs_model]

# The three keys that send from the prompt, as prompt_key gets them whatever ui_keys binds them to: Enter,
# Command-Enter (the full send) and Command-Shift-Enter (the force full send).
PROMPT_SEND_KEYS = ["Enter", "Command+Enter", "Command+Shift+Enter"]

def command_help_rows(config):
    """/help's command rows: COMMAND_HELP, with command_help's rewording of a form it shows and its new forms after. A
    command with no line there still shows, unexplained, so that a missing line is seen."""
    extra = dict(config.get("command_help", {}))
    rows = []
    for forms, command, text in COMMAND_HELP:
        for form in forms:
            if form in extra:
                text = extra.pop(form)
        if [f for f in forms if f in UNLISTED_FORMS]:
            continue
        if command in COMMANDS:
            rows.append({"id": command, "keys": list(forms), "chords": [], "text": text})
    for form, text in extra.items():
        rows.append({"id": form.split(" ")[0], "keys": [form], "chords": [], "text": text})
    for name in COMMANDS:
        if name not in UNLISTED_COMMANDS and not [r for r in rows if r["id"] == name]:
            rows.append({"id": name, "keys": [name], "chords": [], "text": ""})
    return rows

def _command_problem(name):
    """The one short line for a window command that cannot run with the words typed after it."""
    if name in COMMAND_PROBLEMS:
        return COMMAND_PROBLEMS[name]
    if name == "/account":
        return fill(ACCOUNT_PICKER_OPEN, command = name)   # its keys bind whenever no picker is open
    usage = [forms[0] + ": " + text for forms, _, text in COMMAND_HELP if forms[0].split(" ")[0] == name]
    return fill(TAKES_NOTHING, command = name) + (" " + usage[0] if usage else "")

def nexus_command(text, config):
    """Whether the text is a command nexus runs itself, in every state. One that would buy usage is: held with other words
    it would be one message with them, and the server's answer would be all that is left of it."""
    words = text.split()
    return bool(words) and (words[0].lower() in PURCHASE_COMMANDS or words[0] == "/help" or words[0] in config.get("prompt_commands", NEXUS_COMMANDS))

def slash_command(text, config):
    """Whether the text is a command of any kind, a removed one among them, and so never a prompt for the AI."""
    words = text.split()
    if not words:
        return False
    if nexus_command(text, config) or words[0] in REMOVED_COMMANDS:
        return True
    answered, needs_model = COMMANDS.get(words[0], ("", True))
    return answered == "window" or not needs_model

def _window_command(state, config):
    """What a send key does when the draft is a command the window answers, or None when it is not one."""
    key = state["key"]
    text = state["text"]
    words = text.split()
    typed = " ".join(words)
    if key in ["Enter", "Command+Enter"] and words:
        if words[0] == "/help":
            return [{"op": "help"}]
        if words[0] == "/restart":
            # The AI's restart is the server's, which the window sends it to as typed; the window's is its own.
            own = {"/restart": "send", "/restart window": "restart"}
            return [{"op": own[typed]}] if typed in own else [{"op": "notice", "text": RESTART_TAKES_NOTHING}]
        if typed in ["/quiet", "/quiet on"]:
            return [{"op": "quiet"}]
        if typed in ["/quiet off", "/loud"]:
            return [{"op": "loud"}]
        if words[0] == "/stop":
            return [{"op": "stop_all" if words == ["/stop", "all"] else "stop"}]
        if words[0] == "/new":
            name = " ".join(words[1:])
            return [{"op": "new_session", "text": name}] if name else [{"op": "new_session"}]
        if words[0] == "/merge":
            return [{"op": "merge"}] if typed == "/merge" else [{"op": "notice", "text": MERGE_TAKES_NOTHING}]
        alone = {"/load": "load", "/quit": "quit", "/terminal": "open_terminal", "/close": "close", "/close all": "close_all"}
        if typed in alone:
            return [{"op": alone[typed]}]
    if key == "Enter" and text.strip() == config.get("close_session", {}).get("confirm", CLOSE_CONFIRM):
        return [{"op": "close_session"}]
    # /logout asks first, naming the account (window_cards.star logout): the window's question, never a prompt.
    if text == "/logout":
        if key != "Enter":
            return [{"op": "notice", "text": LOGOUT_NEEDS_ENTER}]
        if not state.get("linked", False):
            return [{"op": "notice", "text": say(config, "connect_sign_out")}]
        if not state.get("account", ""):
            return [{"op": "notice", "text": LOGOUT_NO_ACCOUNT}]
        return [{"op": "sign_out"}]
    if key in ["Enter", "Command+Enter"] and words:
        if words[0] in REMOVED_COMMANDS:
            return [{"op": "notice", "text": REMOVED_COMMANDS[words[0]]}]
        if COMMANDS.get(words[0], ("", False))[0] == "window":
            return [{"op": "notice", "text": _command_problem(words[0])}]
    return None

def logout_selection_changed():
    """The question's answer when its tab no longer shows its conversation."""
    return "The selection changed. Open /logout in the conversation you want to log out of."

def prompt_key(state, config):
    """What a send key does: `state` is {"key": one of PROMPT_SEND_KEYS, "text": the draft, "held": text or files held
    in this window, "busy": the AI works, "queued": prompts sent and not yet read}. The answer is the ops in order:
      hold                 the draft joins the held text
      release              the held text and the draft are sent
      nudge                the nudge's sound and the scanner's flash; it sends nothing by itself
      take_queue           the server interrupts and hands the AI every queued prompt
      interrupt, release   the full send: sent, and the AI interrupted to read it
      send, queue          a command, or a prompt where hold_on_enter is off
      notice               one line for the person; the draft stays
      and the window commands (help, stop, load, new_session, ...).
    """
    # A slash command runs the same on every send key; this is the one place that says so.
    if state["key"] in PROMPT_SEND_KEYS and slash_command(state["text"], config):
        state = dict(state, key = "Enter")
    command = _window_command(state, config)
    if command != None:
        return command
    key = state["key"]
    empty = not state["text"].strip()
    held = state.get("held", False)
    busy = state.get("busy", False)
    queued = state.get("queued", 0) > 0

    # The LOCKED table, row by row. Nothing typed and nothing held: the nudge, with the take when prompts sent wait
    # unread (Enter: while the AI works; Command-Enter: also idle, to wake it).
    if empty and not held and key == "Command+Enter":
        return [{"op": "nudge"}, {"op": "take_queue"}] if queued else [{"op": "nudge"}]
    if empty and not held and key == "Enter":
        return [{"op": "nudge"}, {"op": "take_queue"}] if busy and queued else [{"op": "nudge"}]
    if config.get("hold_on_enter", False) and not nexus_command(state["text"], config):
        # The full send: Command-Enter with text held here or prompts waiting there. The force full send:
        # Command-Shift-Enter, always. Both nudge; the force full send interrupts only while the AI works.
        full_send = key == "Command+Enter" and (held or queued)
        if full_send or key == "Command+Shift+Enter":
            if full_send or busy:
                return [{"op": "nudge"}, {"op": "interrupt"}, {"op": "release"}]
            return [{"op": "nudge"}, {"op": "release"}]
        if key == "Command+Enter" or (key == "Enter" and empty):
            return [{"op": "release"}]
        if key == "Enter":
            return [{"op": "hold"}]
    if key == "Enter":
        return [{"op": "send"}]
    if key == "Command+Enter":
        return [{"op": "queue"}]
    return []

def prompt_history(tab, commands):
    """What was sent in a session, newest first, for Up in an empty prompt: the person's transcript entries and queue
    (oldest first in `tab`), with each submitted command where it was typed; a run of one text once (v1.0.80:
    src/prompt_history.h)."""
    transcript = tab.get("transcript", [])
    messages = [entry["text"] for entry in transcript] + tab.get("queue", [])
    origins = [entry["origin"] for entry in transcript if entry.get("origin")]
    before = {}
    for command in commands:
        at = command["at"]
        seen = len([origin for origin in origins if origin <= at["through"]])
        index = min(len(messages), seen + at["ahead"])
        before.setdefault(index, []).append(command["text"])
        if command.get("echo") and index < len(messages) and messages[index] == command["echo"]:
            messages[index] = ""
    history = []
    for i in range(len(messages), -1, -1):
        for text in reversed(before.get(i, [])):
            if text and (not history or text != history[-1]):
                history.append(text)
        if i and messages[i - 1] and (not history or messages[i - 1] != history[-1]):
            history.append(messages[i - 1])
    return history

def prompt_history_step(index, key, history):
    """The entry Up or Down moves to; -1 is the empty prompt. It does not wrap."""
    if key == "Up":
        return min(index + 1, len(history) - 1)
    if key == "Down":
        return max(index - 1, -1)
    return index

def _ops(key, text, held = False, busy = False, queued = 0):
    return [o["op"] for o in prompt_key({"key": key, "text": text, "held": held, "busy": busy, "queued": queued},
                                        {"hold_on_enter": True})]

def test_the_locked_table():
    # docs/ui-configuration.md, "In the composer | Press | Result", its eight rows in order.
    rows = [
        ("Ordinary text, Enter", _ops("Enter", "hi"), ["hold"]),
        ("Ordinary text over held text, Enter", _ops("Enter", "hi", held = True, busy = True, queued = 1), ["hold"]),
        ("Empty, text held, Enter", _ops("Enter", "", held = True), ["release"]),
        ("Empty, text held, working, Enter", _ops("Enter", "", held = True, busy = True, queued = 1), ["release"]),
        ("A draft, nothing waiting, Command-Enter", _ops("Command+Enter", "hi", busy = True), ["release"]),
        ("Text held, Command-Enter", _ops("Command+Enter", "", held = True, busy = True), ["nudge", "interrupt", "release"]),
        ("Text held, a new draft, Command-Enter", _ops("Command+Enter", "hi", held = True), ["nudge", "interrupt", "release"]),
        ("A draft, Command-Shift-Enter, working", _ops("Command+Shift+Enter", "hi", busy = True), ["nudge", "interrupt", "release"]),
        ("A draft, Command-Shift-Enter, idle", _ops("Command+Shift+Enter", "hi"), ["nudge", "release"]),
        ("Empty, Enter, working with unread", _ops("Enter", "", busy = True, queued = 1), ["nudge", "take_queue"]),
        ("Empty, Enter, working, none unread", _ops("Enter", "", busy = True), ["nudge"]),
        ("Empty, Enter, idle", _ops("Enter", "", queued = 1), ["nudge"]),
        ("Queued, a draft, Command-Enter", _ops("Command+Enter", "hi", queued = 1), ["nudge", "interrupt", "release"]),
        ("Queued, empty, Command-Enter", _ops("Command+Enter", " ", queued = 1), ["nudge", "take_queue"]),
        ("Empty, nothing waiting, Command-Enter", _ops("Command+Enter", "", busy = True), ["nudge"]),
    ]
    for what, got, want in rows:
        if got != want:
            fail(what + ": " + str(got) + ", the table says " + str(want))
    if _ops("Enter", "/Extra-Usage now", held = True) != ["send"] or _ops("Command+Enter", "/upgrade", held = True) != ["send"]:
        fail("a command that would buy usage goes alone")
    if _ops("Command+Shift+Enter", "/info", busy = True, held = True, queued = 2) != ["send"]:
        fail("a command is never held, queued or a full send")
