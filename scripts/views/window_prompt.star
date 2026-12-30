"""The prompt: its box, the bubbles that stand above it, which keys send, hold and clear, and what each does.

The window composes three things from here: view(state, layer), the prompt's box under the conversation; bubbles(state,
layer), what the person said that the conversation does not show yet, which stand under its last entry; and event(state,
event, layer). The draft itself never comes here: the engine's prompt (app/window_prax/elements/prompt.h names every field
of its node) edits it, and draws it, from the look below.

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
once the files on their way are there), take_queue, clear_composer, clear_prompt, sign_in, prompt_notice (text), command_ran (remember),
picker_open (kind), set_account (name). v1.0.80: src/view.cpp promptKey, src/frame_host.cpp submit and sendRefused.
"""

load("scripts/views/attachments.star", "attachment_not_loaded_text", "attachment_uploading_text", "paste_too_long_text")
load("scripts/views/commands.star", "PROMPT_SEND_KEYS", "prompt_key", "slash_command")
load("scripts/views/window_accounts.star", "open_picker", "shown_as", "usable")
load("scripts/views/window_config.star", "CLEAR_DRAFT_KEYS", "PROMPT_SELECTION_SHORTCUTS", "client_config", "normal_chord", "prompt_style", "send_chords", "ui_keys")
load("scripts/views/window_reply.star", "IMAGE_CORNER_SHARE", "PROMPT_PADDING_X", "reply_look")
load("scripts/views/window_transcript.star", "CARET_HEIGHT", "PROMPT_HEIGHT", "entry_look")
load("scripts/views/window_sounds.star", "EVENT_CUES", sound_event = "event")
load("scripts/views/window_words.star", "ACCOUNTS_KNOWN", "ACCOUNTS_NONE", "ACT_NEEDS_SERVER", "ACT_REFUSED", "NO_SUCH_ACCOUNT", "fill", "say")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# What prompt_key may ask for that this window does itself. Its other window commands (/merge, ...) go to the
# server as typed, which says what it can do with each, until the piece that shows them carries them out.
_CARRIED_OUT = ["load", "new_session", "open_terminal", "close", "hold", "release", "nudge", "take_queue", "interrupt", "send", "queue", "notice", "ask_logout"]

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

def edit_chords(layer = {}, platform = "macos"):
    """The keys that are the prompt's only for the draft it holds, by what they do: "older" and "newer" step through what
    was sent here, from an empty prompt; "remove_image", at the draft's start, takes away the newest image that goes with
    it. Anywhere else each is the text's own key. "repeats" lists those a held key goes on with."""
    config = client_config(layer)
    keys, flags = ui_keys(config, platform), config["ui_flags"]
    names = [("remove_attachment", "remove_image")]
    if flags["prompt_history"]:
        names += [("history_previous", "older"), ("history_next", "newer")]
    out = {normal_chord(keys.get(key, ""), platform): name for key, name in names}
    out.pop("", None)
    return {"chords": out, "repeats": ["older", "newer"] if flags["prompt_history_repeat"] else []}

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

def stop_refused_text(reason):
    """A stop that was not done."""
    return "Could not stop: " + reason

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
    if name == None and words[1].lower() == "auto":
        name = "!auto"      # the server's to choose again (scripts/policy/account_choice.star)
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
        # The same press as the window's clear_composer: the draft goes, and a goal is stopped at once.
        return [{"do": "clear_composer"}]
    config = client_config(layer)
    text = state["text"]
    command = slash_command(text, config)
    words = text.split()
    # Without the Prax window (a build that has none, or a frame it could not draw) no picker opens: the words go to the
    # server, which answers /model and /effort in the conversation.
    pickers = state.get("cards", True)
    if pickers and words in [["/model"], ["/effort"]]:
        return [{"do": "command_ran", "remember": False}] + open_picker(words[0][1:])
    if pickers and words[:1] == ["/secrets"]:
        return _secrets_command(words, config)
    if pickers and words[:1] == ["/account"]:
        return _account_command(words, state, config)
    if state.get("sign_in", False) and not command:
        # The account has lost its login: the press signs it in, with no sound but the page, and what is typed stays.
        return [{"do": "sign_in"}]
    ops = prompt_key(state, config)
    names = [op["op"] for op in ops]
    if names == ["sign_out"]:
        # /logout asks first, naming the account: the window's logout question, cleared of its draft. The question's
        # answer submits the sign-out to the server (window_actions.cpp ask_logout). A slash command runs the same on
        # every send key (commands.star prompt_key), so every one asks.
        return [{"do": "ask_logout", "account": state.get("account", "")}]
    if names == ["help"] and state.get("cards", True):   # a window that draws no card has no sheet to show
        return [{"do": "show_help"}, {"do": "clear_draft"}]     # it ran, so it leaves the draft; what is held stays
    if [n for n in names if n not in _CARRIED_OUT or (n in ["load", "open_terminal"] and not pickers)] or (command and words[0] == "/account"):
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
        elif name == "new_session":     # Command-N typed; the words after it name the session
            out += [{"do": "command_ran", "remember": True}, {"do": "new_session", "name": op.get("text", "")}]
        elif name == "open_terminal":
            out += [{"do": "command_ran", "remember": True}, {"do": "open_terminal"}]
        elif name == "close":           # Command-W without its question; the AI's last session is cleared
            out += [{"do": "command_ran", "remember": True}, {"do": "close_session"}]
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
            waits = state.get("uploading", False) and " ".join(text.split()) not in _NEVER_WAIT and words[:1] != ["/stop"]
            out += (_sound("prompt_sent") if _is_goal(text) or not command else []) + [{"do": "send_draft", "after_files": waits}]
    return out

# ---- The box ----------------------------------------------------------------------------------------------------------

# What v1.0.80 kept in code (src/window_app.h PromptStyle and TranscriptStyle, src/style.h, src/view.cpp), each the default
# of a setting of the same name.
MAX_LINES = 8                        # prompt_style.max_lines: it grows this far, then scrolls
TEXT_LIMIT = 32 * 1024               # bytes of a draft, the server's own limit
PASTE_FILE_BYTES = 4096              # a paste this long goes with the message as pasted.txt
PASTE_FILE_MOST = 32 * 1024 * 1024   # and no longer than this, the server's limit on a file
STYLED_SPANS = 64                    # the Markdown spans that take their faces
BOLD_WEIGHT = 700                    # ui_style.bold_weight
PENDING_DASH_SECONDS = 2             # transcript_style.pending_dash_seconds: the held bubble's dashes, a step
PENDING_TEXT_PULSE = 0.10            # how much of its light its text gives up, and how often
PENDING_TEXT_SECONDS = 2.8
SCANNER_CURVE = [[0, 0], [0.5, 1], [1, 0]]
SCANNER_SECONDS = 1.5
SCANNER_PEAK = 3
SCANNER_PULSE_FLOOR = 0.12

def _shows(state):
    return bool(state.get("session", {}).get("id", ""))

def _covered(state):
    """Whether a menu or a card has the keys: the prompt shows no caret and no selection meanwhile. `link.holds` is the
    card over a window that lost its server."""
    return (bool(state.get("menu", {}).get("open")) or bool(state.get("picker", {}).get("kind")) or bool(state.get("modal", {}).get("open")) or
            bool(state.get("link", {}).get("holds")))

def _chords(config, name, platform):
    chord = normal_chord(ui_keys(config, platform).get(name, ""), platform)
    return [chord] if chord else []

def _edge_chords(config, edge, platform):
    # The chords that take the selection on to an end of the text (the layer's prompt_selection_shortcuts).
    bound = config.get("prompt_selection_shortcuts", PROMPT_SELECTION_SHORTCUTS)
    return [normal_chord(chord, platform) for chord, to in bound.items() if to == edge and chord]

def prompt_node(state, layer = {}, scale = 1):
    """The prompt of the session the window shows."""
    config = client_config(layer)
    ui, style, prompt = config["ui_style"], config["transcript_style"], prompt_style(config)
    platform = state.get("window", {}).get("platform", "macos")
    caret = prompt.get("caret_height", CARET_HEIGHT) * scale
    return {
        "kind": "prompt",
        "key": "prompt",
        "session": state["session"]["id"],
        "active": not _covered(state),
        # Typing anywhere in an AI's tab types here, but while the find bar or a selected message has the keys.
        "focus": not state.get("find", {}).get("open", False) and not state.get("transcript", {}).get("selected", False),
        "animate": style["idle_animations"] == True,
        "battery_idle_seconds": style["battery_animation_idle_seconds"],
        "limit": TEXT_LIMIT,
        "paste": {
            "file_bytes": PASTE_FILE_BYTES,
            "quote": config["ui_flags"]["paste_as_quote"],
            "link": config["ui_flags"]["paste_link_plain"],
        },
        "spans": STYLED_SPANS,
        "width_percent": prompt["width"],
        "height": prompt.get("height", PROMPT_HEIGHT) * scale,
        "padding_x": prompt.get("padding_x", PROMPT_PADDING_X) * scale,
        "line_pitch": ui["line_pitch"] * scale,
        "max_lines": prompt.get("max_lines", MAX_LINES),
        "fill": prompt["fill"],
        "border": prompt["border"],
        "border_width": ui["prompt_border_width"],
        "radius": prompt["radius"] * scale,
        "ink": prompt["ink"],
        "bold": prompt["bold"],
        "bold_weight": ui.get("bold_weight", BOLD_WEIGHT),
        "strong_weight": config.get("message_card", {}).get("email_weight", BOLD_WEIGHT),
        "normal_weight": ui["normal_weight"],
        "markup_opacity": ui["prompt_markup_opacity"],
        "text_peak": prompt["text_peak"],
        # Its quotes, code and links as the message it will be shows them.
        "text": reply_look(layer, "person", scale),
        "copy": _chords(config, "copy", platform),
        "cut": _chords(config, "cut", platform),
        "select_start": _edge_chords(config, "start", platform),
        "select_end": _edge_chords(config, "end", platform),
        "caret": {
            "ink": prompt["caret_ink"],
            "off": prompt["fill"],
            "height": caret,
            "width": caret * prompt["caret_aspect"],
            "radius": prompt["caret_radius"] * scale,
            "offset_y": prompt["caret_offset_y"] * scale,
            "gap": prompt["caret_gap"] * scale,
            "thin": ui["insertion_caret_width"] * scale,
            "thin_min": ui["insertion_caret_min_width"],
            # Its light is the scanner's one lamp's, in its colours, half a cycle from it on the bar's own clock.
            "dim": ui["scanner_dim_gain"],
            "core": ui["scanner_core"],
            "peak": style.get("scanner_peak", SCANNER_PEAK),
            "glow_radius": ui["scanner_glow_radius"] * scale,
            "glow_strength": ui["scanner_glow_strength"],
            "curve": style.get("scanner_curve", SCANNER_CURVE),
            "motion": style.get("scanner_motion", "ease"),
            "seconds": style.get("scanner_seconds", SCANNER_SECONDS),
            "floor": style.get("scanner_pulse_floor", SCANNER_PULSE_FLOOR),
        },
        "selection": {
            "opacity": ui["selection_opacity"],
            "floor": ui["caret_floor"],
            "amplitude": ui["selection_pulse_amplitude"],
            "peak": prompt["caret_peak"],
            "curve": prompt["caret_curve"],
            "motion": prompt["caret_motion"],
            "seconds": prompt["caret_seconds"],
        },
    }

def tray(state, layer = {}, scale = 1):
    """The images that go with the next message, the newest of them, in the order they came; none when there is none.
    A failed chip keeps its stamp, and its reason is a line under the row."""
    prompt_state = state.get("prompt", {})
    count = prompt_state.get("images", 0)
    failures = prompt_state.get("failures", [])
    if not count and not failures:
        return []
    config = client_config(layer)
    nodes = []
    if count:
        ui, prompt = config["ui_style"], config["prompt_style"]
        size = ui["attachment_stamp_size"] * scale
        room = ui["footer_padding"] * scale
        first = max(0, count - max(1, int(ui["attachment_stamp_stack"])))
        stamps = [{
            "kind": "stamp",
            "key": "stamp." + str(i),
            "session": state["session"]["id"],
            "index": i,
            "size": size,
            "radius": min(config["transcript_style"]["radius"] * scale, size * IMAGE_CORNER_SHARE),
            "fill": prompt["fill"],
            "outline_ink": prompt["border"],
            "outline_width": ui["output_border_width"] * scale,
        } for i in range(first, count)]
        if first:
            stamps.append({"kind": "label", "key": "stamps_more", "text": say(config, "attachment_more", count = first),
                           "role": "meta", "ink": config["transcript_style"]["status_ink"], "wrap": "auto", "preserve": True})
        # On the prompt's left edge, one room from the conversation above and from the prompt below.
        nodes.append({"kind": "row", "key": "tray", "flex": "fixed", "align": "center", "wrap": True, "gap": room,
                      "width_percent": prompt["width"], "margin_bottom": room, "children": stamps})
    ink = config.get("ui_colors", {}).get("credits_outline", "#ea3d38")
    for i, reason in enumerate(failures):
        nodes.append({"kind": "label", "key": "attachment_failed." + str(i),
                      "text": say(config, "attachment_failed", reason = reason), "role": "meta", "ink": ink,
                      "wrap": "auto", "preserve": True})
    return nodes

def view(state, layer = {}):
    """The foot of the window: the prompt, centred, with its room above and below, and over it what goes with it."""
    if not _shows(state):
        return []
    room = client_config(layer)["ui_style"]["footer_padding"]
    return [{"kind": "column", "key": "footer", "flex": "fixed", "align": "center", "padding_top": room, "padding_bottom": room,
             "children": tray(state, layer) + [prompt_node(state, layer)]}]

# ---- The bubbles above it ---------------------------------------------------------------------------------------------

def bubbles(state, layer = {}, scale = 1):
    """What the person said that the conversation does not show yet, top to bottom: what waits unread on the server and
    what is on its way, as sent messages, and what is held, dashed, always the lowest."""
    prompt = state.get("prompt", {})
    config = client_config(layer)
    ui, style = config["ui_style"], config["transcript_style"]
    look = entry_look("person", {}, layer, scale)
    # A bubble of the foot has no ink of its own for a word that is a whole message (entry_look's inks).
    look.pop("inks", None)
    out = []
    for name in ["queued", "sending"]:
        for i, text in enumerate(prompt.get(name, [])):
            out.append({"kind": "bubble", "key": name + "." + str(i), "look": look, "text": text, "session": state["session"]["id"]})
    held = prompt.get("held", "")
    if held:
        pending = {
            "width": style["pending_outline_width"] * scale,
            "ink": config["prompt_style"]["caret_ink"],
            "dash": ui["pending_dash_length"],
            "gap": ui["pending_dash_gap"],
            "seconds": style.get("pending_dash_seconds", PENDING_DASH_SECONDS),
            "breath": style.get("pending_text_pulse", PENDING_TEXT_PULSE),
            "breath_seconds": style.get("pending_text_seconds", PENDING_TEXT_SECONDS),
            "still": style["idle_animations"] != True,
        }
        # Its outline is the dashes: it has none of a sent message's (transcript_style.sent_outline_width).
        out.append({"kind": "bubble", "key": "held", "look": dict(look, pending = pending, outline_width = 0), "text": held})
    return out

# ---- Its events -------------------------------------------------------------------------------------------------------

def event(state, event, layer = {}):
    """The prompt's own keys, and what its box says happened; [] for another's event."""
    if not _shows(state) or _covered(state):
        return []
    kind = event["kind"]
    if kind == "prompt_cut":
        return [{"do": "prompt_cut", "given": event["given"], "kept": event["kept"]}]
    if kind == "prompt_pasted":
        if event["bytes"] > PASTE_FILE_MOST:
            return [_notice(paste_too_long_text())]
        return [{"do": "attach_text", "clip": event["clip"]}]
    if kind == "prompt_copied":
        return _sound("copied")
    if kind != "key" or state.get("find", {}).get("open", False):
        return []
    name = prompt_chords(layer, state.get("window", {}).get("platform", "macos")).get(event["chord"])
    if name == None:
        return []
    return [{"do": "none"}] if event["repeat"] else [{"do": "prompt_key", "key": name}]

# ---- Tests ------------------------------------------------------------------------------------------------------------

_STATE = {
    "window": {"width": 1000, "height": 780, "platform": "linux"},
    "session": {"id": "7", "ai": "ada"},
    "prompt": {"empty": True, "held": "one", "sending": ["two"], "queued": ["three", "four"]},
}

def test_the_box():
    node = view(_STATE)[0]["children"][0]
    if node["session"] != "7" or not node["active"] or not node["focus"]:
        fail("the prompt of the shown session has the keys")
    if view({"session": {}}) != []:
        fail("a dashboard has no prompt")
    covered = prompt_node(dict(_STATE, picker = {"kind": "model"}))
    if covered != prompt_node(dict(_STATE, menu = {"open": "session"})):
        fail("a picker covers it as a menu does")
    if covered["active"] or prompt_node(dict(_STATE, find = {"open": True}))["focus"]:
        fail("a menu takes the caret, and the find bar the keys")
    if prompt_node(dict(_STATE, link = {"ready": True, "holds": True}))["active"]:
        fail("the card of a lost server takes the caret")
    if prompt_node(_STATE, {"prompt_style": {"fill": "#123456"}})["fill"] != "#123456":
        fail("the layer's fill")
    node = prompt_node(_STATE, {"prompt_selection_shortcuts": {"Control+J": "end"}})
    if node["select_end"] != ["Control+J"] or node["select_start"] != []:
        fail("the layer's keys take the selection to an end: " + str([node["select_start"], node["select_end"]]))

def test_the_tray():
    state = dict(_STATE, prompt = {"images": 6})
    row = view(state)[0]["children"][0]
    if [n["key"] for n in row["children"]] != ["stamp.2", "stamp.3", "stamp.4", "stamp.5", "stamps_more"]:
        fail("the newest four, and how many more: " + str([n["key"] for n in row["children"]]))
    if len(view(_STATE)[0]["children"]) != 1:
        fail("no image, no row")
    failed = dict(_STATE, prompt = {"images": 1, "failures": ["gone"]})
    children = view(failed)[0]["children"]
    said = [n for n in children if str(n.get("key", "")).startswith("attachment_failed")]
    if len(said) != 1 or said[0]["text"] != "Attachment failed: gone":
        fail("a failed chip says why: " + str(said))
    if [n["key"] for n in children[0]["children"]] != ["stamp.0"]:
        fail("the failed chip stays in the row")

def test_edit_chords():
    said = edit_chords({"ui_keys": {"history_previous": "Command+K", "remove_attachment": ""}, "ui_flags": {"prompt_history_repeat": False}})
    if said["chords"].get("Command+K") != "older" or "remove_image" in said["chords"].values() or said["repeats"] != []:
        fail("the layer's keys and flags: " + str(said))
    if "older" in edit_chords({"ui_flags": {"prompt_history": False}})["chords"].values():
        fail("history off")

def test_the_bubbles_order():
    nodes = bubbles(_STATE)
    if [n["text"] for n in nodes] != ["three", "four", "two", "one"]:
        fail("unread, then on its way, then held: " + str([n["text"] for n in nodes]))
    if [n["key"] for n in nodes if "pending" in n["look"]] != ["held"]:
        fail("only what is held is dashed")
    outlined = bubbles(_STATE, {"transcript_style": {"sent_outline_width": 3}})
    if [n["look"].get("outline_width", 0) for n in outlined if n["key"] == "held"] != [0]:
        fail("what is held has the dashes and no outline besides")
    if bubbles(dict(_STATE, prompt = {"empty": True})) != []:
        fail("nothing waits")

def test_events():
    if event(_STATE, {"kind": "prompt_cut", "given": 40000, "kept": 32768})[0]["do"] != "prompt_cut":
        fail("a cut is said")
    layer = {"ui_keys": {"submit": "Command+J"}}
    press = {"kind": "key", "chord": "Command+J", "repeat": False}
    if event(_STATE, press, layer) != [{"do": "prompt_key", "key": "Enter"}]:
        fail("the layer's key sends")
    if event(_STATE, dict(press, repeat = True), layer) != [{"do": "none"}]:
        fail("a held key's repeat is taken and does nothing")
    if event(dict(_STATE, menu = {"open": "session"}), press, layer) != [] or event(_STATE, dict(press, chord = "A"), layer) != []:
        fail("a key that is not the prompt's")

def _press(key, text = "", held = False, busy = False, queued = 0, linked = True, account = "acct-one", **more):
    state = {"key": key, "text": text, "held": held, "busy": busy, "queued": queued, "linked": linked,
             "account": account, "waits": held or bool(text.strip())}
    state.update(more)
    out = []
    for action in prompt_actions(state, {}):
        name = action["do"]
        out.append(action["cue"] if name == "sound" else name + ("+interrupt" if action.get("interrupt") else "") + ("+after" if action.get("after_files") else ""))
    return out

def test_a_long_paste_is_a_file():
    pasted = {"kind": "prompt_pasted", "clip": "paste-1", "bytes": PASTE_FILE_BYTES}
    if event(_STATE, pasted) != [{"do": "attach_text", "clip": "paste-1"}]:
        fail("a long paste goes with the message")
    if event(_STATE, dict(pasted, bytes = PASTE_FILE_MOST + 1))[0]["do"] != "prompt_notice":
        fail("one past the server's limit is said")
    flags = prompt_node(_STATE, {"ui_flags": {"paste_as_quote": False}})["paste"]
    if flags["quote"] or not flags["link"]:
        fail("each setting is the prompt's: " + str(flags))

def test_help_opens_its_sheet():
    if _press("Enter", "/help") != ["show_help", "clear_draft"]:
        fail("/help is the window's: " + str(_press("Enter", "/help")))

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
    NUDGE_CUE, HOLD_CUE, SEND_CUE = [EVENT_CUES[e] for e in ["nudged", "prompt_held", "prompt_sent"]]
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
        ("a stop of all while files go", _press("Enter", "/stop all", uploading = True), ["send_draft"]),
        ("a goal while files go", _press("Enter", "/goal win", uploading = True), [SEND_CUE, "send_draft+after"]),
        ("a goal", _press("Enter", "/goal win"), [SEND_CUE, "send_draft"]),
        ("a goal cleared", _press("Enter", "/goal clear"), ["send_draft"]),
        ("a logout", _press("Enter", "/logout"), ["ask_logout"]),
        ("a logout on a full send", _press("Command+Enter", "/logout"), ["ask_logout"]),
        ("a logout with words after it", _press("Enter", "/logout now"), ["prompt_notice"]),
        ("a logout with no server", _press("Enter", "/logout", linked = False), ["prompt_notice"]),
        ("a logout with no confirmed account", _press("Enter", "/logout", account = ""), ["prompt_notice"]),
        ("a window command not carried out here yet", _press("Enter", "/merge"), ["send_draft"]),
        ("a new session", _press("Enter", "/new"), ["command_ran", "new_session"]),
        ("a new session with a name", _press("Command+Enter", "/new release notes"), ["command_ran", "new_session"]),
        ("a terminal", _press("Enter", "/terminal"), ["command_ran", "open_terminal"]),
        ("a terminal in a window that draws none", _press("Enter", "/terminal", cards = False), ["send_draft"]),
        ("the session closed", _press("Enter", "/close"), ["command_ran", "close_session"]),
        ("every session closed", _press("Enter", "/close all"), ["send_draft"]),
        ("a path", _press("Enter", "/usr/local"), [HOLD_CUE, "hold"]),
        ("clear", _press("clear", "hi"), ["clear_composer"]),
        ("signed out, Enter", _press("Enter", "hi", sign_in = True), ["sign_in"]),
        ("signed out, nothing typed", _press("Enter", sign_in = True), ["sign_in"]),
        ("signed out, a full send", _press("Command+Enter", "hi", held = True, sign_in = True), ["sign_in"]),
        ("signed out, a command", _press("Enter", "/info", sign_in = True), ["send_draft"]),
        ("signed out, clear", _press("clear", "hi", sign_in = True), ["clear_composer"]),
        ("clear of nothing", _press("clear"), ["clear_composer"]),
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
        return prompt_actions(dict({"key": key, "text": text, "held": False, "busy": False, "queued": 0, "waits": True, "ai": "ada", "accounts": accounts, "cards": True}, **more), {})
    for key, text, kind, remember in [
        ("Enter", "/model", "model", False), ("Command+Enter", " /effort ", "effort", False),
        ("Enter", "/load", "load", True), ("Enter", "/account", "account", True),
    ]:
        if do(key, text) != [{"do": "command_ran", "remember": remember}] + open_picker(kind):
            fail(text + ": " + str(do(key, text)))
        if [a["do"] for a in do("Enter", text, cards = False)] != ["send_draft"]:
            fail("with no picker to open, " + text + " goes to the server")
    if do("Enter", "/account B@Example.com") != [{"do": "command_ran", "remember": True}, {"do": "set_account", "name": "b"}]:
        fail("/account takes the email in any case")
    if do("Enter", "/account auto")[1:] != [{"do": "set_account", "name": "!auto"}]:
        fail("/account auto leaves the account to the server")
    for text, more, said in [
        ("/account nobody", {}, "No account nobody here. Accounts: Work, b@example.com, work"),
        ("/account WORK", {}, "No account WORK here. Accounts: Work, b@example.com, work"),   # two are called that
        ("/account x", {"accounts": []}, "No account x here. This AI has no accounts."),
        ("/account a b", {}, "Use /account followed by one account email."),
        ("/account", {"accounts": None}, "ada has no accounts on this server, or a switch is on its way."),
    ]:
        if do("Enter", text, **more) != [{"do": "prompt_notice", "text": said}]:
            fail(text + ": " + str(do("Enter", text, **more)))
