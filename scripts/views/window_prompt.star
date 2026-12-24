"""The prompt: which keys send, hold and clear, and what each does, as a list of actions.

The engine (app/engine/prompt_keys.cpp) calls two functions here, from its key press:

  prompt_chords(layer, platform)   {chord: name}: the send keys, by their names in commands.star PROMPT_SEND_KEYS, and
                                   "clear". Asked once for each layer and script version, so typing runs no rule.
  prompt_actions(state, layer)     what one press does, in order: the sound first, then what the person sees, then what
                                   goes to the server. `state` is prompt_key's (commands.star, where the LOCKED table
                                   is), with "waits": whether anything of the draft or the held text would go,
                                   "uploading": files of an earlier message are still on their way, "not_loaded": the
                                   name of an image that cannot go yet, and "too_long":
                                   the held text and the draft together pass the limit.

The actions, all in app/engine/window_actions.cpp: sound (cue), nudge, hold, release (interrupt), send_draft (after_files:
once the files on their way are there), take_queue, clear_prompt, prompt_notice (text), command_ran (remember),
picker_open (kind), set_account (name). v1.0.80: src/view.cpp promptKey, src/frame_host.cpp submit and sendRefused.
"""

load("scripts/views/attachments.star", "attachment_not_loaded_text", "attachment_uploading_text")
load("scripts/views/commands.star", "PROMPT_SEND_KEYS", "prompt_key", "slash_command")
load("scripts/views/window_config.star", "CLEAR_DRAFT_KEYS", "client_config", "normal_chord", "send_chords")
load("scripts/views/window_pickers.star", "shown_as", "usable")
load("scripts/views/window_rules.star", "open_picker")
load("scripts/views/window_sounds.star", "EVENT_CUES", sound_event = "event")
load("scripts/views/window_words.star", "ACCOUNTS_KNOWN", "ACCOUNTS_NONE", "ACT_NEEDS_SERVER", "ACT_REFUSED", "NO_SUCH_ACCOUNT", "fill", "say")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# What prompt_key may ask for that this window does itself. Its other window commands (/help, /new, ...) go to the
# server as typed, which says what it can do with each, until the piece that shows them carries them out.
_CARRIED_OUT = ["load", "hold", "release", "nudge", "take_queue", "interrupt", "send", "queue", "notice"]

def prompt_chords(layer = {}, platform = "macos"):
    """Every chord that is the prompt's own, with its name."""
    config = client_config(layer)
    out = {}
    for chord in config.get("clear_draft_keys", CLEAR_DRAFT_KEYS):
        out[normal_chord(chord, platform)] = "clear"
    for name, chord in zip(PROMPT_SEND_KEYS, send_chords(config)):
        out[normal_chord(chord, platform)] = name
    out.pop("", None)
    return out

def _sound(happened):
    # One a press, first: the cue that window_sounds.star has for what the press did.
    return sound_event(happened)

def _notice(text):
    return {"do": "prompt_notice", "text": text}

def refused_text(reason):
    """A message or a command that did not go; its words are the person's again."""
    return "Could not send prompt: " + reason if reason else "The server declined the prompt."

def act_refused_text(command, reason, connected):
    """A session that was not loaded, or an account not changed: said in the conversation the tab shows."""
    if not connected:
        return ACT_NEEDS_SERVER
    return fill(ACT_REFUSED.get(command, ACT_REFUSED[""]), reason = reason)

def cancelled_text(ai):
    """The AI was stopped with commands still waiting for a message's files."""
    return "Queued commands for " + ai + " were cancelled."

# The commands that do not wait for a message's files: these alone only ask, and a stop ends the files too.
_NEVER_WAIT = ["/info", "/usage", "/name", "/model", "/effort", "/agents", "/stop"]

def _is_goal(text):
    # `/goal <text>` is a send like any other: its text goes to the AI.
    words = text.split()
    return len(words) > 1 and words[0] == "/goal" and words[1:] != ["clear"]

def _account_named(accounts, typed):
    """The one account whose shown name is `typed`, in any case, or whose own name it is; None unless exactly one is
    (src/account_menu.h accountNamed)."""
    found = {a["name"]: True for a in accounts if shown_as(a).lower() == typed.lower() or a["name"] == typed}
    return list(found)[0] if len(found) == 1 else None

def _account_command(words, state, config):
    """/account alone opens the accounts; with a name after it, the session goes to that account. What it cannot do it says,
    and the words stay typed (src/view.cpp shortcut, AccountMenu)."""
    if len(words) > 2:
        return [_notice(say(config, "select_usage", command = words[0]))]
    if state.get("accounts") == None:
        return [_notice(say(config, "account_switch_pending", ai = state.get("ai", "")))]
    if len(words) == 1:
        return [{"do": "command_ran", "remember": True}] + open_picker("account")
    accounts = [a for a in state["accounts"] if usable(a)]
    name = _account_named(accounts, words[1])
    if name == None:
        known = fill(ACCOUNTS_KNOWN, names = ", ".join([shown_as(a) for a in accounts])) if accounts else ACCOUNTS_NONE
        return [_notice(fill(NO_SUCH_ACCOUNT, name = words[1], known = known))]
    return [{"do": "command_ran", "remember": True}, {"do": "set_account", "name": name}]

_NAME = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_"

def _is_entry(name):
    return 0 < len(name) and len(name) <= 128 and not name[0].isdigit() and not [c for c in name.elems() if c not in _NAME]

def _secrets_command(words, config):
    """/secrets, /secrets NAME and /secrets set NAME open the vault's pages (src/view.cpp promptKey)."""
    action = "names" if len(words) == 1 else "set" if words[1] == "set" else "show"
    named = words[2:] if action == "set" else words[1:]
    if len(named) > 1 or (action != "names" and not (named and _is_entry(named[0]))):
        return [_notice(config["ui_text"]["secrets_usage"])]
    return [{"do": "vault_open", "action": action, "name": named[0] if named else "", "typed": True, "refused": config["ui_text"]["secrets_needs_account"]}]

def prompt_actions(state, layer = {}):
    """The actions of one press of a key of prompt_chords."""
    if state["key"] == "clear":
        return (_sound("prompt_cleared") if state["waits"] else []) + [{"do": "clear_prompt"}]
    config = client_config(layer)
    text = state["text"]
    command = slash_command(text, config)
    words = text.split()
    # Without the Prax window (a build that has none, or a frame it could not draw) no picker opens: the words go to the
    # server, which answers /model and /effort in the conversation.
    pickers = state.get("pickers", False)
    if pickers and words in [["/model"], ["/effort"]]:
        return [{"do": "command_ran", "remember": False}] + open_picker(words[0][1:])
    if pickers and words[:1] == ["/secrets"]:
        return _secrets_command(words, config)
    if pickers and words[:1] == ["/account"]:
        return _account_command(words, state, config)
    ops = prompt_key(state, config)
    names = [op["op"] for op in ops]
    if [n for n in names if n not in _CARRIED_OUT or (n == "load" and not pickers)] or (command and words[0] == "/account"):
        ops = [{"op": "send" if command else "hold"}]
        names = [ops[0]["op"]]
    out = []
    nudged = "nudge" in names
    for op in ops:
        name = op["op"]
        if name == "nudge":
            out += _sound("nudged") + [{"do": "nudge"}]
        elif name == "notice":
            out.append(_notice(op["text"]))
        elif name == "load":
            out += [{"do": "command_ran", "remember": True}] + open_picker("load")
        elif name == "take_queue":
            out.append({"do": "take_queue"})
        elif name in ["hold", "release"] and state.get("too_long", False):
            out.append(_notice(say(config, "combined_message_limit")))
        elif name == "hold":
            out += _sound("prompt_held") + [{"do": "hold"}]
        elif name == "release":
            if not state["waits"]:
                continue   # a full send with nothing to send is its nudge
            if state.get("uploading", False):
                out.append(_notice(attachment_uploading_text()))
                continue
            if state.get("not_loaded", ""):
                out.append(_notice(attachment_not_loaded_text(state["not_loaded"])))
                continue
            # A full send's one sound is the nudge.
            out += ([] if nudged else _sound("prompt_sent")) + [{"do": "release", "interrupt": "interrupt" in names}]
        elif name in ["send", "queue"]:
            if state.get("uploading", False) and not command:
                out.append(_notice(attachment_uploading_text()))
                continue
            if _is_goal(text) and state.get("not_loaded", ""):
                out.append(_notice(attachment_not_loaded_text(state["not_loaded"])))
                continue
            waits = state.get("uploading", False) and " ".join(text.split()) not in _NEVER_WAIT
            out += (_sound("prompt_sent") if _is_goal(text) or not command else []) + [{"do": "send_draft", "after_files": waits}]
    return out

def _press(key, text = "", held = False, busy = False, queued = 0, **more):
    state = {"key": key, "text": text, "held": held, "busy": busy, "queued": queued, "waits": held or bool(text.strip())}
    state.update(more)
    out = []
    for action in prompt_actions(state, {}):
        name = action["do"]
        out.append(action["cue"] if name == "sound" else name + ("+interrupt" if action.get("interrupt") else "") + ("+after" if action.get("after_files") else ""))
    return out

def test_the_locked_table():
    # The cues are read from window_sounds.star, so that changing one fails no test and is taken live.
    NUDGE_CUE, HOLD_CUE, SEND_CUE = [EVENT_CUES[e] for e in ["nudged", "prompt_held", "prompt_sent"]]
    # docs/ui-configuration.md, "In the composer | Press | Result": the table's rows, down to the sound and the order.
    for what, got, want in [
        ("text, Enter", _press("Enter", "hi"), [HOLD_CUE, "hold"]),
        ("empty, held, Enter", _press("Enter", held = True), [SEND_CUE, "release"]),
        ("empty, held, working, Enter", _press("Enter", held = True, busy = True, queued = 1), [SEND_CUE, "release"]),
        ("text, nothing waiting, Command-Enter", _press("Command+Enter", "hi", busy = True), [SEND_CUE, "release"]),
        ("held, Command-Enter", _press("Command+Enter", held = True, busy = True), [NUDGE_CUE, "nudge", "release+interrupt"]),
        ("held and text, idle, Command-Enter", _press("Command+Enter", "hi", held = True), [NUDGE_CUE, "nudge", "release+interrupt"]),
        ("text, working, Command-Shift-Enter", _press("Command+Shift+Enter", "hi", busy = True), [NUDGE_CUE, "nudge", "release+interrupt"]),
        ("text, idle, Command-Shift-Enter", _press("Command+Shift+Enter", "hi"), [NUDGE_CUE, "nudge", "release"]),
        ("empty, working, unread, Enter", _press("Enter", busy = True, queued = 1), [NUDGE_CUE, "nudge", "take_queue"]),
        ("empty, working, Enter", _press("Enter", busy = True), [NUDGE_CUE, "nudge"]),
        ("empty, idle, Enter", _press("Enter", " "), [NUDGE_CUE, "nudge"]),
        ("text, unread, Command-Enter", _press("Command+Enter", "hi", queued = 1), [NUDGE_CUE, "nudge", "release+interrupt"]),
        ("empty, unread, Command-Enter", _press("Command+Enter", queued = 1), [NUDGE_CUE, "nudge", "take_queue"]),
        ("empty, nothing waiting, Command-Enter", _press("Command+Enter"), [NUDGE_CUE, "nudge"]),
        ("empty, working, Command-Shift-Enter", _press("Command+Shift+Enter", busy = True), [NUDGE_CUE, "nudge"]),
    ]:
        if got != want:
            fail(what + ": " + str(got) + ", not " + str(want))

def test_refusals_and_commands():
    NUDGE_CUE, HOLD_CUE, SEND_CUE, CLEAR_CUE = [EVENT_CUES[e] for e in ["nudged", "prompt_held", "prompt_sent", "prompt_cleared"]]
    for what, got, want in [
        ("too long to hold", _press("Enter", "hi", held = True, too_long = True), ["prompt_notice"]),
        ("a full send too long", _press("Command+Enter", "hi", held = True, too_long = True), [NUDGE_CUE, "nudge", "prompt_notice"]),
        ("while files go", _press("Enter", held = True, uploading = True), ["prompt_notice"]),
        ("an image not here yet", _press("Enter", held = True, not_loaded = "a.png"), ["prompt_notice"]),
        ("a hold while files go", _press("Enter", "hi", uploading = True), [HOLD_CUE, "hold"]),
        ("a command", _press("Command+Shift+Enter", "/info", held = True, busy = True), ["send_draft"]),
        ("a question while files go", _press("Enter", "/usage", uploading = True), ["send_draft"]),
        ("a setting while files go", _press("Enter", "/model opus", uploading = True), ["send_draft+after"]),
        ("a stop while files go", _press("Enter", "/stop", uploading = True), ["send_draft"]),
        ("a stop the server does not know while files go", _press("Enter", "/stop all", uploading = True), ["send_draft+after"]),
        ("a goal while files go", _press("Enter", "/goal win", uploading = True), [SEND_CUE, "send_draft+after"]),
        ("a goal", _press("Enter", "/goal win"), [SEND_CUE, "send_draft"]),
        ("a goal cleared", _press("Enter", "/goal clear"), ["send_draft"]),
        ("a window command not carried out here yet", _press("Enter", "/new"), ["send_draft"]),
        ("a path", _press("Enter", "/usr/local"), [HOLD_CUE, "hold"]),
        ("clear", _press("clear", "hi"), [CLEAR_CUE, "clear_prompt"]),
        ("clear of nothing", _press("clear"), ["clear_prompt"]),
    ]:
        if got != want:
            fail(what + ": " + str(got) + ", not " + str(want))

def test_secrets():
    def do(text):
        action = prompt_actions({"key": "Enter", "text": text, "held": False, "busy": False, "queued": 0, "waits": True, "pickers": True}, {})[0]
        return (action["action"], action["name"]) if action["do"] == "vault_open" else action["text"]
    usage = "Use /secrets, /secrets NAME or /secrets set NAME."
    for text, want in [
        ("/secrets", ("names", "")), (" /secrets  EXAMPLE_KEY ", ("show", "EXAMPLE_KEY")), ("/secrets set EXAMPLE_KEY", ("set", "EXAMPLE_KEY")),
        ("/secrets set", usage), ("/secrets A B", usage), ("/secrets set A B", usage), ("/secrets 1A", usage), ("/secrets A-B", usage),
        ("/secrets " + "A" * 129, usage), ("/secrets " + "A" * 128, ("show", "A" * 128)),
    ]:
        if do(text) != want:
            fail(text + ": " + str(do(text)))

def test_chords_follow_the_layer():
    layer = {"ui_keys": {"submit": "Command+J"}, "clear_draft_keys": ["Command+K"]}
    chords = prompt_chords(layer)
    if chords.get("Command+J") != "Enter" or chords.get("Command+K") != "clear" or "Enter" in chords:
        fail("the prompt's keys are the layer's: " + str(chords))

def test_the_commands_that_open_a_picker():
    # Each is the draft and leaves it; /load and /account come back with Up, as in v1.
    accounts = [{"name": "auto"}, {"name": "a", "label": "Work", "email": ""}, {"name": "b", "label": "", "email": "b@example.com"}, {"name": "c", "label": "work", "email": ""}]
    def do(key, text, **more):
        return prompt_actions(dict({"key": key, "text": text, "held": False, "busy": False, "queued": 0, "waits": True, "ai": "ada", "accounts": accounts, "pickers": True}, **more), {})
    for key, text, kind, remember in [
        ("Enter", "/model", "model", False), ("Command+Enter", " /effort ", "effort", False),
        ("Enter", "/load", "load", True), ("Enter", "/account", "account", True),
    ]:
        if do(key, text) != [{"do": "command_ran", "remember": remember}] + open_picker(kind):
            fail(text + ": " + str(do(key, text)))
        if [a["do"] for a in do("Enter", text, pickers = False)] != ["send_draft"]:
            fail("with no picker to open, " + text + " goes to the server")
    if do("Enter", "/account B@Example.com") != [{"do": "command_ran", "remember": True}, {"do": "set_account", "name": "b"}]:
        fail("/account takes the email in any case")
    for text, more, said in [
        ("/account nobody", {}, "No account nobody here. Accounts: Work, b@example.com, work"),
        ("/account WORK", {}, "No account WORK here. Accounts: Work, b@example.com, work"),   # two are called that
        ("/account x", {"accounts": []}, "No account x here. This AI has no accounts."),
        ("/account a b", {}, "Use /account followed by one account email."),
        ("/account", {"accounts": None}, "ada has no accounts on this server, or a switch is on its way."),
    ]:
        if do("Enter", text, **more) != [{"do": "prompt_notice", "text": said}]:
            fail(text + ": " + str(do("Enter", text, **more)))
