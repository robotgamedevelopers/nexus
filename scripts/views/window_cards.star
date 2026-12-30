"""The window's cards: a value asked for (a secret, a sign-in's code), a question, and the lock.

Every one is the same card (v1.0.80 src/view.cpp modalCard): centred on the whole window, over the window dimmed, the tab
strip too, with the breathing outline; one title, the lines and the field its declaration asks for (window_rules.star
_modals, the layer's `modals`), and nothing else: no buttons. Return answers it, and Escape or a press outside backs out.

view(state, layer) gives the card that shows, [] for none; lock_view(state, layer) the only thing a locked window shows.
What is typed is never here: the field's node names no value, and the state holds none (app/engine/window_state.h).
"""

load("scripts/views/secret_words.star", words_of_ask = "ask_line")
load("scripts/views/window_config.star", "client_config", "normal_chord", "ui_keys")
load("scripts/views/window_help.star", "help_sheet")
load("scripts/views/window_rules.star", "lost_key_passes", "modals")
load("scripts/views/window_tabs.star", "header_height")
load("scripts/views/window_sounds.star", sound_event = "event")
load("scripts/views/window_words.star", "fill")

# What v1.0.80 kept in its code: a value the layer may still give (src/ui_settings.h, window_accounts.star).
HEADING_GAP = 0.8
PULSE = {"scanner_curve": [[0, 0], [0.5, 1], [1, 0]], "scanner_motion": "ease", "scanner_seconds": 1.5, "scanner_pulse_floor": 0.12, "scanner_peak": 3}

_NAMES = {"archive": "archive_session", "secret": "secret", "logout": "logout"}

def _outline(config):
    """The ring of a card that has the person's input: the prompt's caret, breathing slower (src/view.cpp modalOutline)."""
    transcript = dict(PULSE)
    transcript.update(config["transcript_style"])
    return {
        "width": transcript["modal_outline_width"],
        "ink": config["prompt_style"]["caret_ink"],
        "still": not transcript["idle_animations"],
        "battery_idle_seconds": transcript["battery_animation_idle_seconds"],
        "curve": transcript["scanner_curve"],
        "motion": transcript["scanner_motion"],
        "seconds": transcript["scanner_seconds"] * max(1, transcript["modal_pulse_slowdown"]),
        "floor": transcript["scanner_pulse_floor"],
        "dim": config["ui_style"]["scanner_dim_gain"],
        "peak": max(1, transcript["scanner_peak"]),
    }

def _hex2(value):
    digits = "0123456789abcdef"
    return digits[value // 16] + digits[value % 16]

def _card(config, key, children, wide = False):
    message = config["message_card"]
    ui = config["ui_style"]
    card = {
        "kind": "card",
        "key": key,
        "modal": True,
        "width": (message["ask_width_em"] if wide else message["selector_width_em"]) * ui["body_size"],
        "margin": ui["dialog_margin"],
        "padding_x": ui["bubble_padding_x"],
        "padding_y": ui["bubble_padding_y"],
        "fill": message["fill"],
        "radius": message["radius"],
        "outline": _outline(config),
        "children": children,
    }
    card["dim"] = {"color": "#000000" + _hex2(int(message["backdrop_opacity"] * 255 + 0.5))}
    return card

def plain_card(config, key, title, lines, field = None):
    """A modal of a title, lines and a field, or none (src/view.cpp modalCard): wide with one."""
    children = [_line(title, "display")] + [_line(line, "body") for line in lines if line]
    return _card(config, key, children + ([field] if field else []), wide = field != None)

def pill(config, kind, key):
    """The one long pill a value is typed or shown in."""
    return dict(_pill(config), kind = kind, key = key)

def rows_card(config, key, window, message, child, strip = 0):
    """A card of rows (src/view.cpp selectorModalCard with its face): `child`, a selector, in it. `message` is the
    message_card in force, with what the rows add to it; `window`, the window's size. With `strip`, the height of the tab
    strip, the strip stays as it is: not dimmed, its tabs pressed as ever, and the card never tall enough to reach it."""
    card = _card(config, key, [child])
    ui = config["ui_style"]
    # The face reaches past the card's own box; both stay in the window.
    card["width"] = min(message["selector_width_em"] * ui["body_size"], window["width"] / (1 + 2 * message["side_extension"] / 100.0))
    card["margin"] = 0
    card["padding_x"] = ui["selector_padding_lines"] * ui["line_pitch"]
    card["extend_x"] = message["side_extension"]
    card["extend_y"] = message["vertical_extension"]
    if strip:
        card["dim"]["top"] = strip
        card["clear_top"] = strip
        card["max_height"] = max(0, window["height"] - 2 * strip) / (1 + 2 * message["vertical_extension"] / 100.0)
    return card

def _line(text, role, align = "center"):
    return {"kind": "label", "text": text, "role": role, "tone": "inverse", "wrap": "wrap", "align": align}

def vault_typed_line(account, name, why, layer = {}):
    """What the card says that asks for an entry's value; `why` is a word's name in ui_text (src/frame_host.cpp openVault,
    fetchVault; src/view.cpp askLine)."""
    text = client_config(layer)["ui_text"]
    if why == "vault_enter_value":
        return name + ": " + text[why]
    return text[why] if why else account + ": " + name

def ask_line(ask):
    """What an ask's card says (secret_words.star ask_line); a sign-in's code has its own words."""
    if ask["kind"] == "code":
        return ""
    return words_of_ask(ask["asker"], ask["account"], ask["what"], ask["why"], ask["own"])

def _pill(config):
    ui = config["ui_style"]
    prompt = config["prompt_style"]
    return {
        "kind": "secret_field",
        "key": "secret-value",
        "height": ui["line_pitch"] + ui["bubble_padding_y"],
        "margin_top": config["message_card"].get("heading_gap", HEADING_GAP) * ui["line_pitch"],
        "fill": prompt["fill"],
        "border": {"width": ui["prompt_border_width"], "color": prompt["border"]},
    }

def _help(config, window):
    """/help's sheet, as wide and tall as what it holds (src/view.cpp helpSheet); its colours and sizes are `help`'s."""
    sheet = help_sheet(config, window.get("platform", "macos"), window.get("version", ""))
    card = _card(config, "help", [{"kind": "help_sheet", "key": "help-sheet", "sheet": sheet, "radius": config["message_card"]["radius"]}])
    for field in ["width", "padding_x", "padding_y", "fill"]:
        card.pop(field)
    card["margin"] = 0
    card["dim"] = {"color": "#000000" + _hex2(int(sheet["dim"] * 255 + 0.5))}
    return card

def _disconnected(config, layer, refusal = ""):
    """The server is lost: one still card over a dashboard or an AI's tab, the strip clear and working beside it
    (src/view.cpp disconnectedCard). `refusal`, the line of a server whose wire this window cannot read, in its label's
    place."""
    card = _card(config, "disconnected", [_line(refusal or config["ui_text"]["disconnected_label"], "display")])
    card.pop("width")
    card["modal"] = False
    card["margin"] = 0
    card["dim"]["top"] = header_height(layer)
    card["outline"]["still"] = card["outline"]["still"] or dict(config["transcript_style"]).get("disconnected_outline_still", True)
    return card

def view(state, layer = {}):
    """The card that shows, as a list of one node; [] for none."""
    modal = state.get("modal", {})
    if not modal.get("open"):
        return [_disconnected(client_config(layer), layer, state["link"].get("refusal", ""))] if state.get("link", {}).get("holds") else []
    config = client_config(layer)
    if modal["open"] == "vault":
        return []   # window_vault.star's
    if modal["open"] == "help":
        return [_help(config, state["window"])]
    declared = modals(config)[_NAMES[modal["open"]]]
    fields = {}
    if modal["open"] == "secret":
        ask = state.get("secrets", {}).get("ask") or {
            "kind": "secret", "account": modal.get("account", ""), "what": modal.get("what", ""), "asker": "", "why": "", "own": "",
        }
        vault = state.get("secrets", {}).get("vault")
        if vault:   # the person's own page, over any ask that waits
            fields["ask"] = vault_typed_line(vault["account"], vault["name"], vault["why"], layer)
        else:
            fields["ask"] = config["ui_text"]["sign_in_code_hint"] if ask["kind"] == "code" else ask_line(ask)
        fields.update({"account": ask["account"], "what": ask["what"], "why": ask["why"]})
    elif modal["open"] == "logout":
        # The question names the account by its email, as /logout asks: the label the server confirmed for it, its
        # name where none is known (app/engine/window_sections/modal.cpp logout).
        fields["account"] = modal.get("label", "") or modal.get("account", "")
    else:
        fields["session"] = modal["session"] or config["ui_text"].get("session_unnamed", "session")
    align = "center" if declared["title_align"] == "center" else "start"
    children = [_line(fill(declared["title"], **fields), "display" if declared["title_size"] == "large" else "body", align)]
    for line in declared["lines"]:
        text = fill(line, **fields)
        if text:
            children.append(_line(text, "body", align))
    has_field = bool(declared["fields"])
    if modal["open"] == "secret":
        children.append(_pill(config))
    return [_card(config, modal["open"], children, wide = has_field)]

def lock_message(lock, text, platform):
    """What the lock's card says under its title: why it is locked and what to do (src/client_lock.cpp lockMessage)."""
    method = text.get("lock_method_" + platform, text["lock_method_macos"])
    if lock.get("prompting"):
        return fill(text["lock_prompting"], method = method)
    again = fill(text["lock_again_key"], method = method)
    detail = fill(text["lock_detail"], detail = lock["detail"]) if lock.get("detail") else ""
    words = {
        "sleep": "lock_sleep",
        "screen": "lock_screen_lock",
        "switch": "lock_session_switch",
        "background": "lock_background",
        "idle": "lock_idle",
        "failed": "lock_failed",
        "cancelled": "lock_cancelled",
        "unavailable": "lock_unavailable",
    }.get(lock.get("reason"))
    if words == None:
        return again
    return fill(text[words], method = method, detail = detail, again = again, retry = text["lock_retry_key"])

def lock_view(state, layer = {}):
    """The locked window's one card. It reads the lock, the window's size and the settings, and nothing else is there."""
    config = client_config(layer)
    lock = state["lock"]
    text = config["ui_text"]
    card = _card(config, "lock", [
        _line(text["lock_title_prompting"] if lock.get("prompting") else text["lock_title"], "display"),
        _line(lock_message(lock, text, state["window"].get("platform", "macos")), "body_small"),
    ])
    card.pop("dim")
    card.pop("width")
    card["margin"] = 0
    card["pressable"] = True
    return [card]

def _is_key(chord, name, config, platform):
    own = normal_chord(ui_keys(config, platform).get(name, ""), platform)
    return own != "" and own == chord

def event(state, event, layer = {}):
    """The actions of an input while a card shows, [] for one that is not a card's.

    A key the card does not have does nothing in the window: the engine gives it to the card's field, if it has one, and
    to nothing else."""
    locked = state["lock"]["locked"]
    if not locked and not state.get("modal", {}).get("open"):
        if state.get("link", {}).get("holds") and event["kind"] == "key" and not lost_key_passes(state, event["chord"], layer):
            return [{"do": "none"}]
        return []
    platform = state["window"].get("platform", "macos")
    if locked:
        if event["kind"] == "card_pressed":
            return [{"do": "ask_unlock"}]
        if event["kind"] == "key" and not event["repeat"] and _is_key(event["chord"], "confirm", client_config(layer), platform):
            return [{"do": "ask_unlock"}]
        # Escape hides the overlay. v1.0.80 src/view.cpp lockScreen.
        if event["kind"] == "key" and not event["repeat"] and _is_key(event["chord"], "dismiss", client_config(layer), platform):
            return [{"do": "hide_window"}]
        return [{"do": "none"}]
    if state["modal"]["open"] == "help":
        # Fully modal: Escape alone closes it, and the element scrolls it; no press, no other key does anything.
        dismiss = event["kind"] == "key" and not event["repeat"] and _is_key(event["chord"], "dismiss", client_config(layer), platform)
        return [{"do": "card_dismiss" if dismiss else "none"}]
    if event["kind"] == "card_outside":
        return [{"do": "card_dismiss"}]
    if event["kind"] != "key":
        return []
    config = client_config(layer)
    for name, action in [("confirm", "card_accept"), ("dismiss", "card_dismiss")]:
        if _is_key(event["chord"], name, config, platform):
            if event["repeat"]:
                return [{"do": "none"}]
            # Return on a card that has a value sends it, and is heard (src/view.cpp askCard).
            sends = name == "confirm" and state["modal"]["open"] == "secret" and not state["modal"].get("empty", True)
            vault = state.get("secrets", {}).get("vault")
            sends = sends and not (vault and vault["page"] == "saving")
            return (sound_event("modal_accepted") if sends else []) + [{"do": action}]
    return []

_ASK = {"kind": "secret", "id": "4", "account": "acct-a", "what": "oauth-token", "asker": "ada", "why": "to sign in", "own": "", "provider": ""}

def _state(modal, ask = None, lock = {"locked": False}):
    return {
        "window": {"width": 1000, "height": 780, "platform": "macos"},
        "lock": lock,
        "modal": modal,
        "secrets": {"ask": ask},
    }

def test_an_ask_says_who_and_why():
    if ask_line(_ASK) != "ada: to sign in":
        fail(ask_line(_ASK))
    if ask_line(dict(_ASK, why = "")) != "ada: acct-a: oauth-token":
        fail("with no reason, the account and the name")
    if ask_line(dict(_ASK, asker = "", why = "", own = "vault-entry", what = "EXAMPLE_KEY")) != "Enter value for EXAMPLE_KEY (acct-a)":
        fail("a vault entry has nexus's words")

def test_the_secret_card_has_its_field():
    card = view(_state({"open": "secret"}, _ASK))[0]
    if [c["kind"] for c in card["children"]] != ["label", "secret_field"] or card["children"][0]["text"] != "ada: to sign in":
        fail("a title and a field")
    if view(_state({"open": "secret", "account": "acct-a", "what": "EXAMPLE_KEY"}))[0]["children"][0]["text"] != "acct-a: EXAMPLE_KEY":
        fail("a dialog no request opened says what it is for")
    if view(_state({"open": "secret"}, _ASK), {"modals": {"secret": {"title": "PASTE {ask}"}}})[0]["children"][0]["text"] != "PASTE ada: to sign in":
        fail("the layer's own words")

def test_the_logout_question_names_the_account():
    card = view(_state({"open": "logout", "account": "work"}))[0]
    if [c["kind"] for c in card["children"]] != ["label"] or card["children"][0]["text"] != "Log out of work?":
        fail("the question alone, naming the account")

def test_the_logout_question_names_the_accounts_email():
    card = view(_state({"open": "logout", "account": "work", "label": "pat@example.com"}))[0]
    if card["children"][0]["text"] != "Log out of pat@example.com?":
        fail("the question names the email, as the account is signed in")

def test_a_question_has_no_buttons():
    card = view(_state({"open": "archive", "session": "tidy up"}))[0]
    if [c["kind"] for c in card["children"]] != ["label"] or card["children"][0]["text"] != "Archive tidy up?":
        fail("the question alone")

def test_the_help_sheet_is_a_card_and_only_escape_closes_it():
    state = _state({"open": "help"})
    card = view(state)[0]
    if [c["kind"] for c in card["children"]] != ["help_sheet"] or not card["children"][0]["sheet"]["sections"] or card["dim"]["color"] != "#00000080":
        fail("the sheet over the window half darkened")
    if view(state, {"help": {"title": "KEYS"}})[0]["children"][0]["sheet"]["title"] != "KEYS":
        fail("the layer's own words")
    if event(state, {"kind": "key", "chord": "Escape", "repeat": False}) != [{"do": "card_dismiss"}]:
        fail("Escape closes it")
    for other in [{"kind": "card_outside", "card": "help"}, {"kind": "key", "chord": "Enter", "repeat": False}, {"kind": "key", "chord": "Command+T", "repeat": False}]:
        if event(state, other) != [{"do": "none"}]:
            fail("and nothing else does anything")

def test_a_lost_server_holds_its_tab_and_no_more():
    state = dict(_state({"open": ""}), link = {"ready": False, "holds": True}, tabs = {"tabs": [{"id": "1", "kind": "ai", "ai": "ada", "title": "ada"}, {"id": "2", "kind": "terminal", "title": "zsh"}], "selected": "1"}, session = {"id": "7"})
    card = view(state)[0]
    if card["key"] != "disconnected" or card["modal"] or not card["outline"]["still"] or card["dim"]["top"] < 50 or card["children"][0]["text"] != "Disconnected":
        fail("one still card, the strip clear: " + str(card))
    if view(dict(state, link = {"ready": True, "holds": True, "refusal": "update the server"}))[0]["children"][0]["text"] != "update the server":
        fail("a refusal's own line")
    if view(dict(state, modal = {"open": "archive", "session": "tidy up"}))[0]["key"] != "archive" or view(dict(state, link = {"ready": True, "holds": False})) != []:
        fail("a question stands over it, and it goes with the loss")
    layer = {"window_keys": {"Command+2": "tab_2", "Command+T": "open_terminal", "Command+W": "close_tab", "Command+Escape": "stop", "Command+N": "new_session"}}
    for chord, passes in [("Command+2", True), ("Command+T", True), ("Command+W", True), ("Command+Escape", True), ("Escape", True),
                          ("Command+N", False), ("Enter", False), ("Command+Enter", False), ("A", False), ("Command+H", False)]:
        got = event(state, {"kind": "key", "chord": chord, "repeat": False}, layer)
        if (got == []) != passes:
            fail(chord + " under the card: " + str(got))

def test_card_keys():
    state = _state({"open": "secret"}, _ASK)
    def key(chord, repeat = False):
        return event(state, {"kind": "key", "chord": chord, "repeat": repeat})
    if key("Enter") != [{"do": "card_accept"}] or key("Escape") != [{"do": "card_dismiss"}] or key("Enter", True) != [{"do": "none"}]:
        fail("Return and Escape, on the press")
    if [a["do"] for a in event(dict(state, modal = {"open": "secret", "empty": False}), {"kind": "key", "chord": "Enter", "repeat": False}, {})] != ["sound", "card_accept"]:
        fail("a value sent is heard")
    if key("A") != [] or key("Command+T") != []:
        fail("the rest is the field's")
    if event(state, {"kind": "card_outside", "card": "secret"}) != [{"do": "card_dismiss"}]:
        fail("a press outside backs out")
    if event(_state({"open": ""}), {"kind": "key", "chord": "Enter", "repeat": False}) != []:
        fail("with no card, nothing is a card's")

def test_the_lock_says_why_and_only_asks():
    locked = {"window": {"width": 1000, "height": 780, "platform": "macos"}, "lock": {"locked": True, "prompting": False, "reason": "failed", "detail": "no match"}, "link": {"ready": True}}
    card = lock_view(locked)[0]
    said = card["children"][1]["text"]
    if not said.startswith("Not unlocked: Touch ID or your password did not confirm you (no match).") or "dim" in card:
        fail(said)
    if event(locked, {"kind": "key", "chord": "Enter", "repeat": False}) != [{"do": "ask_unlock"}]:
        fail("Return asks the system")
    if event(locked, {"kind": "key", "chord": "Escape", "repeat": False}) != [{"do": "hide_window"}]:
        fail("Escape hides the overlay")
    if event(locked, {"kind": "key", "chord": "Escape", "repeat": True}) != [{"do": "none"}]:
        fail("a held Escape stays")
    for other in [{"kind": "key", "chord": "Command+1", "repeat": False}, {"kind": "tab_chosen", "strip": "ai_tabs", "id": "1"}]:
        if event(locked, other) != [{"do": "none"}]:
            fail("a locked window does nothing else")
