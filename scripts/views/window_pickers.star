"""The pickers: the models, the efforts, an AI's archived sessions (Load), and its accounts.

One card of rows for all of them (docs/ui-spec/07-cards-menus-bars-b.md 7.17 and 7.19; v1.0.80 src/view.cpp
accountSelector, selectorAction): a heading, a row a choice with one of them lit, no buttons. Which rows, their words and
their keys are the rules' (window_rules.star _choice_picker), the same that v1's recorded answers are checked against; how
it looks and what a choice asks of the engine are here.

`state["picker"]` says which is open (window_rules.star picker_state); with none, there is no node and no event is ours.
An account picker has "accounts": [{"name", "label", "email", "needs_sign_in"}], null while the server has not told of them,
and "account", the one in use.

The accounts' card is a modal over the whole window, tabs and all: no key but its own does anything, and a press outside
it closes it. The others leave the strip its presses and its keys (src/view.cpp modalLayer, popupLayer).
"""

load("scripts/views/session_labels.star", "session_unnamed")
load("scripts/views/window_accounts.star", "shown_as", "usable")
load("scripts/views/window_cards.star", "rows_card")
load("scripts/views/window_config.star", "client_config", "normal_chord", "ui_keys")
load("scripts/views/window_rules.star", "key_action", "picker_state", "window_answer")
load("scripts/views/window_sounds.star", sound_event = "event")
load("scripts/views/window_tabs.star", "strip_height")
load("scripts/views/window_words.star", "say")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

PICKER = "picker"

# A row's type: the lit one's and the others' (window_tabs.star kit_theme).
_SELECTED_ROLE = "strong"
_ROW_ROLE = "caption"

def _heading(text):
    return {"text": text, "role": "display", "tone": "inverse", "wrap": "auto", "preserve": True, "align": "center"}

def _row_label(role, ink = None):
    label = {"role": role, "tone": "inverse", "wrap": "auto", "preserve": True, "align": "center"}
    if ink:
        label["ink"] = ink
    return label

def _account_rows(picker, config, ai):
    """/account's rows: every linked account in the server's order, signed in or not; the lit one is `value`, else the one
    in use, else the first (src/view.cpp openAccountDialog)."""
    accounts = list({a["name"]: a for a in picker.get("accounts") or [] if usable(a)}.values())
    names = [a["name"] for a in accounts]
    lit = picker.get("value") or picker.get("account", "")
    if lit not in names and names:
        lit = names[0]
    text = config["ui_text"]
    headings = [text["account_title"]]
    if picker.get("accounts") == None:
        headings.append(say(config, "account_switch_pending", ai = ai))
    elif not accounts:
        headings.append(text["no_linked_accounts"])
    return headings, [{"id": a["name"], "text": shown_as(a), "selected": a["name"] == lit} for a in accounts]

def _choices(state, config):
    """The headings and the rows of the picker that is open."""
    picker = state["picker"]
    if picker["kind"] == "account":
        return _account_rows(picker, config, state.get("session", {}).get("ai", ""))
    headings = []
    rows = []
    for item in window_answer(picker_state(state), config).get("account_items", []):
        if item.get("action"):
            rows.append({"id": item["action"][len("choose:"):], "text": item["text"], "selected": item.get("selected", False)})
        else:
            headings.append(item["text"])
    return headings, rows

def _config(layer):
    # A picker is a card in the window's middle whatever centered_account_menu says: that is where the account's control is.
    return dict(client_config(layer), centered_account_menu = True)

def _open(state):
    return bool(state.get("picker", {}).get("kind")) and not state.get("modal", {}).get("open")

def rows_selector(config, message, key, headings, rows):
    """The rows of a card of rows, `headings` over them; `message` is the message_card in force."""
    pitch = config["ui_style"]["line_pitch"]
    transcript = config["transcript_style"]
    style = config["ui_style"]
    selector = {
        "kind": "selector",
        "key": key,
        "headings": [_heading(line) for line in headings],
        "rows": rows,
        "visible_rows": message["visible_rows"],
        "row_height": pitch * message["row_height"],
        "heading_gap": pitch * message["heading_gap"],
        "row_gap": pitch * message["row_gap"],
        "label": _row_label(_ROW_ROLE),
        "selected_label": _row_label(_SELECTED_ROLE, message["selected_ink"]),
        "radius": message["selected_radius"],
    }
    selector["selected"] = {
        "color": message["selected_fill"],
        "opacity": message["selected_opacity"],
        # With idle animations off the lit row is still, as a tab is.
        "energy": transcript["highlight_energy"] if transcript["idle_animations"] else 0,
        "pulse": style["highlight_sdr_pulse"],
        "flash": style["highlight_sdr_flash"],
        "period": transcript.get("highlight_seconds", 4),
        "flash_seconds": transcript.get("flash_seconds", 0.22),
        "battery_idle_seconds": transcript.get("battery_animation_idle_seconds", 0),
        "hdr_floor": style.get("highlight_hdr_floor", 0.1),
        "hdr_pulse": style.get("highlight_hdr_pulse", 0.1),
        "hdr_flash": style.get("highlight_hdr_flash", 1.25),
    }
    return selector

def view(state, layer = {}):
    """The picker's card, as a list of one node; [] with none open, or under another card."""
    if not _open(state):
        return []
    config = _config(layer)
    message = window_answer(picker_state(state), config)["message_card"]
    headings, rows = _choices(state, config)
    strip = 0 if state["picker"]["kind"] == "account" else strip_height(state, layer)
    return [rows_card(config, PICKER + "_card", state["window"], message, rows_selector(config, message, PICKER, headings, rows), strip)]

# What each happening sounds like (window_sounds.star has the cues); the opening's own is with the action that opens it.
_MOVED = "dialog_moved"
_CHOSEN = "modal_accepted"
_CLOSED = "modal_cancelled"

def _lit(rows):
    for row in rows:
        if row["selected"]:
            return row["id"]
    return ""

def _choose(state, value):
    kind = state["picker"]["kind"]
    if kind == "account":
        return [{"do": "picker_close"}, {"do": "set_account", "name": value}]   # with no cue of its own, as in v1
    chosen = {"do": "load_session", "id": value} if kind == "load" else {"do": "enter_command", "text": "/" + kind + " " + value}
    return sound_event(_CHOSEN) + [{"do": "picker_close"}, chosen]

def _point(rows, value):
    # The light's cue, only when it moves.
    return [{"do": "picker_point", "value": value}] + (sound_event(_MOVED) if value != _lit(rows) else [])

def _is_key(state, chord, name, config):
    platform = state["window"].get("platform", "macos")
    own = normal_chord(ui_keys(config, platform).get(name, ""), platform)
    return own != "" and own == chord

def _account_key(state, chord, repeated, config):
    """/account's keys: Up and Down step the light, always round the ends, Enter picks, Escape closes."""
    def own(name):
        return _is_key(state, chord, name, config)
    _, rows = _choices(state, config)
    if repeated:
        return []
    if own("dismiss"):
        return [{"do": "picker_close"}] + sound_event(_CLOSED)
    if not rows:
        return []
    ids = [row["id"] for row in rows]
    at = ids.index(_lit(rows))
    if own("confirm"):
        return _choose(state, ids[at])
    for name, by in [("previous", -1), ("next", 1)]:
        if own(name):
            return _point(rows, ids[(at + by) % len(ids)])
    return []

def event(state, event, layer = {}):
    """The actions of an input while a picker is open; [] for one that is not the pickers'.

    It takes every key but the tabs', and the accounts' card those too: what it has no use for does nothing."""
    if not _open(state):
        return []
    config = _config(layer)
    kind = event["kind"]
    if kind == "row_picked" and event["list"] == PICKER:
        return _choose(state, event["row"])
    account = state["picker"]["kind"] == "account"
    if kind == "card_outside" and event["card"] == PICKER + "_card":
        return [{"do": "picker_close" if account else "none"}]
    if kind != "key":
        return []
    if account:
        return _account_key(state, event["chord"], event["repeat"], config) or [{"do": "none"}]
    if _is_key(state, event["chord"], "dismiss", config):
        return [{"do": "none"}] if event["repeat"] else [{"do": "picker_close"}] + sound_event(_CLOSED)
    actions = key_action(picker_state(state), {"chord": event["chord"], "repeated": event["repeat"]}, config)
    if actions and actions[0]["do"] == "select_tab":
        return []   # the rules' own (window_rules.star event)
    if not actions or actions[0]["do"] != "account_action":
        return [{"do": "none"}]
    operation, _, value = actions[0]["what"].partition(":")
    if operation == "point":
        return _point(_choices(state, config)[1], value)
    if operation == "choose":
        return _choose(state, value)
    if operation == "picker" and value == "close":
        return [{"do": "picker_close"}] + sound_event(_CLOSED)
    if operation == "picker":
        # The other picker in its place: its light is a new one, which is a move of it.
        there = _choices(dict(state, picker = dict(state["picker"], kind = value, value = "")), config)[1]
        return [{"do": "picker_open", "kind": value}] + (sound_event(_MOVED) if there else [])
    return [{"do": "none"}]

_CATALOG = {
    "order": ["fast", "deep", "default"],
    "models": {"fast": ["low", "high"], "deep": ["low", "medium", "high"], "default": []},
    "labels": {"deep": "Deep"},
    "resolved": {"fast": "fast-4"},
    "default_efforts": {"deep": "medium"},
}

_LAYER = {
    "model_effort_keys": {"Command+M": "model", "Command+E": "effort"},
    "ui_keys": {"confirm": "Enter", "dismiss": "Escape", "previous": "ArrowUp", "next": "ArrowDown"},
    "ui_flags": {"selector_wrap": True},
}

def _state(**picker):
    return {
        "window": {"width": 1000, "height": 780, "platform": "macos"},
        "lock": {"locked": False},
        "modal": {"open": ""},
        "tabs": {"tabs": [{"id": "8", "kind": "ai", "ai": "ada", "title": "ada"}, {"id": "9", "kind": "ai", "ai": "bo", "title": "bo"}], "selected": "8"},
        "session": {"id": "31", "ai": "ada"},
        "prompt": {"empty": True},
        "find": {"open": False},
        "picker": dict({"value": "", "model": "deep", "effort": "", "catalog": _CATALOG}, **picker),
    }

def _rows(state, layer = _LAYER):
    selector = view(state, layer)[0]["children"][0]
    return [h["text"] for h in selector["headings"]], [(r["id"], r["text"], r["selected"]) for r in selector["rows"]]

def test_the_rows():
    for picker, headings, rows in [
        ({"kind": "model"}, 1, [("fast", "fast → fast-4", False), ("deep", "Deep", True)]),
        ({"kind": "effort"}, 1, [("low", "low", False), ("medium", "medium", True), ("high", "high", False)]),
        ({"kind": "effort", "effort": "high", "value": "low"}, 1, [("low", "low", True), ("medium", "medium", False), ("high", "high", False)]),
        ({"kind": "model", "catalog": {}}, 2, []),
        ({"kind": "load", "archived": [{"id": "7", "label": "tidy up"}, {"id": "5", "label": "notes"}]}, 1, [("7", "tidy up", True), ("5", "notes", False)]),
        ({"kind": "load", "archived": []}, 1, []),
        ({"kind": "load", "archived": [], "archived_end": True}, 2, []),
        ({"kind": "load", "archived": [], "archived_end": True, "archived_failed": True}, 1, []),
        ({"kind": "account", "account": "b", "accounts": [{"name": "auto"}, {"name": "a", "label": "Work", "email": ""}, {"name": "b", "label": "", "email": "b@example.com", "needs_sign_in": True}, {"name": "+add"}]}, 1, [("a", "Work", False), ("b", "b@example.com", True)]),
        ({"kind": "account", "accounts": []}, 2, []),
        ({"kind": "account", "accounts": None}, 2, []),
    ]:
        got_headings, got = _rows(_state(**picker))
        if len(got_headings) != headings or got != rows:
            fail(str(picker) + ": " + str(got_headings) + " " + str(got))

def test_a_model_with_two_contexts():
    catalog = {"order": ["fable", "fable-std"], "models": {"fable": [], "fable-std": []},
               "contexts": {"fable": {"family": "fable", "context": "1m"}, "fable-std": {"family": "fable", "context": ""}}}
    if [r[1] for r in _rows(_state(kind = "model", catalog = catalog))[1]] != ["fable (1M)", "fable (standard)"]:
        fail("each says which it is")

def test_an_archived_session_with_no_name():
    got = _rows(_state(kind = "load", archived = [{"id": "7", "label": ""}], archived_end = True))[1]
    if got != [("7", session_unnamed(), True)]:
        fail(str(got))

def test_the_strip_is_the_accounts_card_alone_to_cover():
    model = view(_state(kind = "model"), _LAYER)[0]
    strip = strip_height(_state(kind = "model"), _LAYER)
    if strip <= 0 or model["clear_top"] != strip or model["dim"]["top"] != strip or model["max_height"] >= 780 - 2 * strip:
        fail("the strip is clear of the model picker")
    # A camera housing with no room beside it: the tabs stand under it, and are as clear.
    below = _state(kind = "model")
    below["window"] = dict(below["window"], width = 300, notch = {"left": 50, "top": 0, "right": 250, "bottom": 32})
    if view(below, _LAYER)[0]["clear_top"] != strip + 32:
        fail("the tabs under a camera housing: " + str(view(below, _LAYER)[0]["clear_top"]))
    account = view(_state(kind = "account", accounts = [{"name": "a"}]), _LAYER)[0]
    if "clear_top" in account or "top" in account["dim"] or "max_height" in account:
        fail("the accounts' card is over the whole window")

def test_none_open():
    if view(_state(kind = "")) != [] or view(dict(_state(kind = "model"), modal = {"open": "secret"})) != []:
        fail("no picker, or one under a card, is not drawn")
    if event(_state(kind = ""), {"kind": "key", "chord": "Enter", "repeat": False}, _LAYER) != []:
        fail("with none open no key is a picker's")

def test_keys():
    model = _state(kind = "model")
    account = _state(kind = "account", account = "b", accounts = [{"name": "a"}, {"name": "b"}])
    for what, state, chord, repeat, want in [
        ("down goes round", model, "ArrowDown", False, [{"do": "picker_point", "value": "fast"}] + sound_event(_MOVED)),
        ("up", model, "ArrowUp", False, [{"do": "picker_point", "value": "fast"}] + sound_event(_MOVED)),
        ("its own key steps", model, "Command+M", False, [{"do": "picker_point", "value": "fast"}] + sound_event(_MOVED)),
        ("the other's changes to it", model, "Command+E", False, [{"do": "picker_open", "kind": "effort"}] + sound_event(_MOVED)),
        ("Enter", model, "Enter", False, _choose(model, "deep")),
        ("Escape", model, "Escape", False, [{"do": "picker_close"}] + sound_event(_CLOSED)),
        ("a held key", model, "ArrowDown", True, [{"do": "none"}]),
        ("another key", model, "Command+T", False, [{"do": "none"}]),
        ("typing", model, "A", False, [{"do": "none"}]),
        ("a tab's key is the rules'", model, "Command+2", False, []),
        ("Enter with nothing to choose", _state(kind = "model", catalog = {}), "Enter", False, [{"do": "none"}]),
        ("an account below goes round", account, "ArrowDown", False, [{"do": "picker_point", "value": "a"}] + sound_event(_MOVED)),
        ("Enter on the account in use", account, "Enter", False, _choose(account, "b")),
        ("Escape from the accounts", account, "Escape", False, [{"do": "picker_close"}] + sound_event(_CLOSED)),
        ("typing over the accounts", account, "A", False, [{"do": "none"}]),
        ("a tab's key over the accounts", account, "Command+2", False, [{"do": "none"}]),
    ]:
        got = event(state, {"kind": "key", "chord": chord, "repeat": repeat}, _LAYER)
        if got != want:
            fail(what + ": " + str(got) + ", not " + str(want))

def test_the_shipped_keys_over_a_draft():
    # No layer at all, on a PC, with words in the prompt.
    state = _state(kind = "model")
    state.update({"window": {"width": 640, "height": 360, "platform": "linux"}, "prompt": {"empty": False}})
    for chord in ["ArrowDown", "ArrowUp", "Command+M"]:
        got = event(state, {"kind": "key", "chord": chord, "repeat": False}, {})
        if got != [{"do": "picker_point", "value": "fast"}] + sound_event(_MOVED):
            fail(chord + ": " + str(got) + str(key_action(picker_state(state), {"chord": chord, "repeated": False}, client_config({}))))

def test_a_light_that_stays_is_silent():
    state = _state(kind = "load", archived = [{"id": "7", "label": "tidy up"}])   # the end of the list is not here yet
    if event(state, {"kind": "key", "chord": "ArrowDown", "repeat": False}, _LAYER) != [{"do": "picker_point", "value": "7"}]:
        fail("Down stops at the last row held, with no cue")

def test_a_rebound_way_out():
    layer = dict(_LAYER, ui_keys = dict(_LAYER["ui_keys"], dismiss = "F2"))
    for state in [_state(kind = "model"), _state(kind = "account", accounts = [{"name": "a"}])]:
        if event(state, {"kind": "key", "chord": "F2", "repeat": False}, layer) != [{"do": "picker_close"}] + sound_event(_CLOSED):
            fail("the layer's own key closes it")

def test_what_comes_twice_is_shown_once():
    twice = {"order": ["m", "n", "m", ""], "models": {"m": ["low", "low", "", "high"], "n": []}}
    if [r[0] for r in _rows(_state(kind = "model", model = "m", catalog = twice))[1]] != ["m", "n"]:
        fail("a model")
    if [r[0] for r in _rows(_state(kind = "effort", model = "m", catalog = twice))[1]] != ["low", "high"]:
        fail("an effort")
    if len(_rows(_state(kind = "account", accounts = [{"name": "a"}, {"name": "a"}]))[1]) != 1:
        fail("an account")

def test_presses():
    state = _state(kind = "load", archived = [{"id": "7", "label": "tidy up"}, {"id": "5", "label": "notes"}])
    if event(state, {"kind": "row_picked", "list": PICKER, "row": "5"}, _LAYER) != _choose(state, "5"):
        fail("a press on a row picks it")
    if event(state, {"kind": "card_outside", "card": PICKER + "_card"}, _LAYER) != [{"do": "none"}]:
        fail("a press outside is swallowed")
    accounts = _state(kind = "account", accounts = [{"name": "a"}])
    if event(accounts, {"kind": "card_outside", "card": PICKER + "_card"}, _LAYER) != [{"do": "picker_close"}]:
        fail("and closes the accounts")

def test_what_a_choice_asks():
    for kind, value, want in [
        ("model", "deep", {"do": "enter_command", "text": "/model deep"}),
        ("effort", "low", {"do": "enter_command", "text": "/effort low"}),
        ("load", "7", {"do": "load_session", "id": "7"}),
        ("account", "b", {"do": "set_account", "name": "b"}),
    ]:
        got = _choose(_state(kind = kind), value)
        if [a for a in got if a["do"] != "sound"] != [{"do": "picker_close"}, want]:
            fail(kind + ": " + str(got))

def test_look():
    card = view(_state(kind = "model"), {"message_card": {"fill": "#102030", "visible_rows": 4, "side_extension": 50, "selector_width_em": 1000}})[0]
    if card["fill"] != "#102030" or card["children"][0]["visible_rows"] != 4 or card["width"] != 500:
        fail("the layer's message_card is the picker's look, and its face stays in the window: " + str(card["width"]))
    still = view(_state(kind = "model"), {"transcript_style": {"idle_animations": False}})[0]["children"][0]
    if still["selected"]["energy"] != 0:
        fail("with idle animations off the lit row is still")
