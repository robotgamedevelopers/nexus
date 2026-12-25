"""The prompt: which keys send, hold and clear, and what each does, as a list of actions.

The engine (app/engine/prompt_keys.cpp) calls two functions here, from its key press:

  prompt_chords(layer, platform)   {chord: name}: the send keys, by their names in commands.star PROMPT_SEND_KEYS, and
                                   "clear". Asked once for each layer and script version, so typing runs no rule.
  prompt_actions(state, layer)     what one press does, in order: the sound first, then what the person sees, then what
                                   goes to the server. `state` is prompt_key's (commands.star, where the LOCKED table
                                   is), with "waits": whether anything of the draft or the held text would go,
                                   "uploading": files of an earlier message are still on their way, "not_loaded": the
                                   name of an image that cannot go yet, "too_long":
                                   the held text and the draft together pass the limit, and "sign_in": the account of
                                   the conversation lost its login, and a send signs it in.

The actions, all in app/engine/window_actions.cpp: sound (cue), nudge, hold, release (interrupt), send_draft (after_files:
once the files on their way are there), take_queue, clear_prompt, sign_in, prompt_notice (text). v1.0.80: src/view.cpp promptKey, src/frame_host.cpp submit and sendRefused.
"""

load("scripts/views/attachments.star", "attachment_not_loaded_text", "attachment_uploading_text")
load("scripts/views/commands.star", "PROMPT_SEND_KEYS", "prompt_key", "slash_command")
load("scripts/views/window_config.star", "CLEAR_DRAFT_KEYS", "client_config", "normal_chord", "send_chords")
load("scripts/views/window_sounds.star", "EVENT_CUES", sound_event = "event")
load("scripts/views/window_words.star", "say")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# What prompt_key may ask for that this window does itself. Its other window commands (/help, /load, /new, ...) go to the
# server as typed, which says what it can do with each, until the piece that shows them carries them out.
_CARRIED_OUT = ["hold", "release", "nudge", "take_queue", "interrupt", "send", "queue", "notice", "ask_logout"]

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

def cancelled_text(ai):
    """The AI was stopped with commands still waiting for a message's files."""
    return "Queued commands for " + ai + " were cancelled."

# The commands that do not wait for a message's files: these alone only ask, and a stop ends the files too.
_NEVER_WAIT = ["/info", "/usage", "/name", "/model", "/effort", "/agents", "/stop"]

def _is_goal(text):
    # `/goal <text>` is a send like any other: its text goes to the AI.
    words = text.split()
    return len(words) > 1 and words[0] == "/goal" and words[1:] != ["clear"]

def prompt_actions(state, layer = {}):
    """The actions of one press of a key of prompt_chords."""
    if state["key"] == "clear":
        return (_sound("prompt_cleared") if state["waits"] else []) + [{"do": "clear_prompt"}]
    config = client_config(layer)
    text = state["text"]
    command = slash_command(text, config)
    if state.get("sign_in", False) and not command:
        # The account has lost its login: the press signs it in, with no sound but the page, and what is typed stays.
        return [{"do": "sign_in"}]
    ops = prompt_key(state, config)
    names = [op["op"] for op in ops]
    if names == ["sign_out"]:
        # /logout asks first, naming the account: the window's logout question, cleared of its draft (7.10). The
        # question's answer submits the sign-out to the server (window_actions.star ask_logout).
        return [{"do": "ask_logout", "account": state.get("account", "")}]
    if [n for n in names if n not in _CARRIED_OUT] or (command and text.split()[0] == "/account"):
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

def _press(key, text = "", held = False, busy = False, queued = 0, linked = True, account = "acct-one", **more):
    state = {"key": key, "text": text, "held": held, "busy": busy, "queued": queued, "linked": linked,
             "account": account, "waits": held or bool(text.strip())}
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
        ("a question while files go", _press("Enter", "/model", uploading = True), ["send_draft"]),
        ("a setting while files go", _press("Enter", "/model opus", uploading = True), ["send_draft+after"]),
        ("a stop while files go", _press("Enter", "/stop", uploading = True), ["send_draft"]),
        ("a stop the server does not know while files go", _press("Enter", "/stop all", uploading = True), ["send_draft+after"]),
        ("a goal while files go", _press("Enter", "/goal win", uploading = True), [SEND_CUE, "send_draft+after"]),
        ("a goal", _press("Enter", "/goal win"), [SEND_CUE, "send_draft"]),
        ("a goal cleared", _press("Enter", "/goal clear"), ["send_draft"]),
        ("a window command not carried out here yet", _press("Enter", "/load"), ["send_draft"]),
        ("a logout", _press("Enter", "/logout"), ["ask_logout"]),
        ("a logout on another key", _press("Command+Enter", "/logout"), ["prompt_notice"]),
        ("a logout with words after it", _press("Enter", "/logout now"), ["prompt_notice"]),
        ("a path", _press("Enter", "/usr/local"), [HOLD_CUE, "hold"]),
        ("clear", _press("clear", "hi"), [CLEAR_CUE, "clear_prompt"]),
        ("signed out, Enter", _press("Enter", "hi", sign_in = True), ["sign_in"]),
        ("signed out, nothing typed", _press("Enter", sign_in = True), ["sign_in"]),
        ("signed out, a full send", _press("Command+Enter", "hi", held = True, sign_in = True), ["sign_in"]),
        ("signed out, a command", _press("Enter", "/info", sign_in = True), ["send_draft"]),
        ("signed out, clear", _press("clear", "hi", sign_in = True), [CLEAR_CUE, "clear_prompt"]),
        ("clear of nothing", _press("clear"), ["clear_prompt"]),
    ]:
        if got != want:
            fail(what + ": " + str(got) + ", not " + str(want))

def test_chords_follow_the_layer():
    layer = {"ui_keys": {"submit": "Command+J"}, "clear_draft_keys": ["Command+K"]}
    chords = prompt_chords(layer)
    if chords.get("Command+J") != "Enter" or chords.get("Command+K") != "clear" or "Enter" in chords:
        fail("the prompt's keys are the layer's: " + str(chords))
