# Prompt submission and command help from policy/rules/client/window.star.
# Account selection belongs to the picker before prompt dispatch.
_COMMAND_HELP = [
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
    (["/restart"], "/restart", "Restart window"),
    (["/close"], "/close", "Close session"),
    (["/close all"], "/close", "Close all sessions"),
    (["/quit"], "/quit", "Quit window"),
]

_UNLISTED_COMMANDS = ["/secrets"]

_REMOVED_COMMANDS = {"/select": "Use /account <email>.", "/switch": "Use /account <email>.",
                     "/login": "Use /account <email>."}

_UNLISTED_FORMS = ["/goal"]

def command_help_rows(config):
    extra = dict(config.get("command_help", {}))
    rows = []
    for forms, command, text in _COMMAND_HELP:
        for form in forms:
            if form in extra:
                text = extra.pop(form)
        if [f for f in forms if f in _UNLISTED_FORMS]:
            continue
        if command in _COMMANDS:
            rows.append({"id": command, "keys": list(forms), "chords": [], "text": text})
    for form, text in extra.items():
        rows.append({"id": form.split(" ")[0], "keys": [form], "chords": [], "text": text})
    for name in _COMMANDS:
        if name not in _UNLISTED_COMMANDS and not [r for r in rows if r["id"] == name]:
            rows.append({"id": name, "keys": [name], "chords": [], "text": ""})
    return rows

def _command_usage(name):
    return [forms[0] + ": " + text for forms, command, text in _COMMAND_HELP if forms[0].split(" ")[0] == name]

_COMMAND_PROBLEMS = {
    "/quiet": "/quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on.",
    "/loud": "/loud takes nothing after it: it turns sounds back on.",
    "/quit": "/quit takes nothing after it: type /quit alone to quit this window.",
    "/load": "/load takes nothing after it: it opens this AI's archived sessions, as Command-L does.",
    "/terminal": "/terminal takes nothing after it: it opens a terminal tab, as Command-T does.",
    "/merge": "/merge takes nothing after it: it merges every session of this AI into one.",
    "/close": "/close takes nothing after it but all: /close all closes every session of this AI.",
    "/logout": "/logout takes nothing after it: it logs out of this conversation's account.",
    "/secrets": "Use /secrets, /secrets NAME or /secrets set NAME.",
}

def _command_problem(words):
    name = words[0]
    if name in _COMMAND_PROBLEMS:
        return _COMMAND_PROBLEMS[name]
    if name == "/account":
        return "Close the open picker first, then press Enter on " + name + "."
    usage = _command_usage(name)
    return name + " takes nothing after it." + (" " + usage[0] if usage else "")

_COMMANDS = {
    "/help": ("window", False),
    "/info": ("server", False),
    "/update": ("server", False),
    "/usage": ("server", False),
    "/agents": ("server", False),
    "/account": ("window", False),
    "/logout": ("window", False),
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

_NEXUS_COMMANDS = [name for name in _COMMANDS if not _COMMANDS[name][1]]

def _nexus_command(text, config):
    words = text.split()
    return bool(words) and (words[0] == "/help" or words[0] in config.get("prompt_commands", _NEXUS_COMMANDS))

_PROMPT_SEND_KEYS = ["Enter", "Command+Enter", "Command+Shift+Enter"]

def _slash_command(text, config):
    words = text.split()
    if not words:
        return False
    if _nexus_command(text, config) or words[0] in _REMOVED_COMMANDS:
        return True
    answered, needs_model = _COMMANDS.get(words[0], ("", True))
    return answered == "window" or not needs_model

def prompt_key(state, config):
    if state["key"] in _PROMPT_SEND_KEYS and _slash_command(state["text"], config):
        state = dict(state)
        state["key"] = "Enter"
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/help"]:
        return [{"op": "help"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/restart":
        return [{"op": "restart"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/restart"]:
        return [{"op": "notice", "text": "/restart takes nothing after it. It restarts this window only, never the server or any AI's session."}]
    if state["key"] in ["Enter", "Command+Enter"] and " ".join(state["text"].split()) in ["/quiet", "/quiet on", "/quiet off", "/loud"]:
        return [{"op": "loud" if " ".join(state["text"].split()) in ["/quiet off", "/loud"] else "quiet"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].split() == ["/stop", "all"]:
        return [{"op": "stop_all"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/stop"]:
        return [{"op": "stop"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/load":
        return [{"op": "load"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/quit":
        return [{"op": "quit"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/new"]:
        name = " ".join(state["text"].split()[1:])
        return [{"op": "new_session", "text": name}] if name else [{"op": "new_session"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/merge"]:
        if len(state["text"].split()) != 1:
            return [{"op": "notice", "text": "Use /merge on its own: it merges every session of this AI into one."}]
        return [{"op": "merge"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/terminal":
        return [{"op": "open_terminal"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/close":
        return [{"op": "close"}]
    if state["key"] in ["Enter", "Command+Enter"] and state["text"].split() == ["/close", "all"]:
        return [{"op": "close_all"}]
    if state["key"] == "Enter" and state.get("signed_out") and state["text"].strip() == "/clear":
        return [{"op": "clear_local"}]
    if state["text"] == "/logout":
        if state["key"] == "Enter":
            return [{"op": "sign_out"}]
        return [{"op": "notice", "text": "Press Enter to log out of the selected account."}]
    words = state["text"].split()
    if state["key"] in ["Enter", "Command+Enter"] and words and words[0] in _REMOVED_COMMANDS:
        return [{"op": "notice", "text": _REMOVED_COMMANDS[words[0]]}]
    if (state["key"] in ["Enter", "Command+Enter"] and words and
            _COMMANDS.get(words[0], ("", False))[0] == "window"):
        return [{"op": "notice", "text": _command_problem(words)}]
    if state["key"] == "Command+Enter" and not state["text"].strip() and not state.get("held", False):
        if state.get("queued", 0) > 0:
            return [{"op": "nudge"}, {"op": "take_queue"}]
        return [{"op": "nudge"}]
    if state["key"] == "Enter" and not state["text"].strip() and not state.get("held", False):
        if state.get("busy", False) and state.get("queued", 0) > 0:
            return [{"op": "nudge"}, {"op": "take_queue"}]
        return [{"op": "nudge"}]
    if config.get("hold_on_enter", False) and not _nexus_command(state["text"], config):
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

# src/prompt_history.h receives person entries and the queue oldest first.
# A command stays after messages that were queued or in flight at submission.
def prompt_history(tab, commands):
    transcript = tab.get("transcript", [])
    messages = [entry["text"] for entry in transcript] + tab.get("queue", [])
    origins = [entry["origin"] for entry in transcript if entry.get("origin")]
    before = {}
    for command in commands:
        at = command["at"]
        seen = len([origin for origin in origins if origin <= at["through"]])
        index = min(len(messages), seen + at["ahead"])
        if index not in before:
            before[index] = []
        before[index].append(command["text"])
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
    if key == "Up":
        return min(index + 1, len(history) - 1)
    if key == "Down":
        return max(index - 1, -1)
    return index
