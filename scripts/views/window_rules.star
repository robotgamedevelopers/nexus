"""The window's rules: which keys do what, by tab, menu and card, and what the window shows for its state.

Three calls decide keys:
  key_action(state, key, config)    a key pressed: the action it runs, [] for a key taken that does nothing, None for
                                    a key that is not the window's and goes to the focused field, page or shell
  event(state, event, layer)        key_action for the window's own state: the keys whose action the engine carries out
                                    (window.star asks it)
  session_key(...)                  the same for the session menu's keys and the stop, until the menu's piece moves them
window_answer(state, config) is everything the window shows by rule: the bindings (shortcuts), the panels, the card
rows, the captions and the settings. The other modules hold the parts: window_config.star (the shipped settings and
key maps), window_words.star, commands.star (what a send key does), window_help.star, window_accounts.star.

`state` is v1's window state: {"tab": "ai" | "dashboard" | "terminal" | "extension" | "empty", "active_tab": index,
"tab_count", "prompt_open", "has_status", "account_picker_open", "needs_sign_in", "platform", "limit_offer", "ui": {
"tabs", "draft", "find_open", "choice_kind", "ai_selection", "catalog", ...}}; `config` is client_config(layer).
A binding is [chord, command, argument]. v1.0.80: policy/rules/client/window.star (handle), src/window_app.cpp (what a
binding means) and src/view.cpp (routeSessionMenu, captureShortcuts).
"""

load("scripts/views/commands.star", "NEXUS_COMMANDS", "nexus_command", "prompt_key")
load("scripts/views/window_accounts.star", "describe_accounts", "open_picker")
load("scripts/views/window_find.star", find_chords = "key_chords")
load("scripts/views/model_names.star", "catalog_labels")
load("scripts/views/session_labels.star", "session_unnamed")
load(
    "scripts/views/window_config.star",
    "ACCOUNT_PICKER_KEYS",
    "CLEAR_DRAFT_KEYS",
    "COPY_MESSAGE_KEYS",
    "FIND_BAR_KEYS",
    "FIND_KEYS",
    "HIDE_MODE_KEYS",
    "LIMIT_CHOICE_KEYS",
    "MODEL_EFFORT_KEYS",
    "OUTPUT_SELECTION_KEYS",
    "OVERLAY_HOTKEY",
    "PROMPT_SELECTION_SHORTCUTS",
    "RELOAD_DASHBOARD_KEYS",
    "SESSION_MENU_PASSES",
    "TAB_NAVIGATION",
    "TAB_REORDER",
    "TRANSCRIPT_SCROLL_KEYS",
    "WINDOW_KEYS",
    "client_config",
    "normal_chord",
    "text_steps",
    "prompt_style",
    "send_chords",
    "ui_keys",
)
load("scripts/views/window_help.star", "chord_label", "help_config", "help_sheet")
load("scripts/views/window_layout.star", "accepts", "move", "placed")
load("scripts/views/window_prompt.star", "prompt_chords")
load(
    "scripts/views/window_words.star",
    "ARCHIVE_SESSION",
    "CLEAR_SESSION",
    "LIMIT_ACCOUNT",
    "LIMIT_ACCOUNT_BUTTON",
    "LIMIT_ACCOUNT_OR_MODEL",
    "LIMIT_MODEL",
    "LIMIT_MODEL_BUTTON",
    "LIMIT_MODEL_NAMES",
    "LIMIT_NOTHING",
    "LIMIT_RECONNECTING",
    "PHONE_HIDE_MODE",
    "PHONE_NEW_TERMINAL",
    "PICKER_EMPTY",
    "PICKER_TITLES",
    "SECRET_ASK",
    "SIGN_OUT",
    "TAB_TYPE_GONE",
    "VAULT_TITLE",
    "VAULT_WHY",
    "fill",
)

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# ---- Bindings -------------------------------------------------------------------------------------------------------

def _window_command(action):
    """A window_keys action as the window's command, or None for one it does not know."""
    if action.startswith("tab_") and action[4:].isdigit() and int(action[4:]) >= 1:
        return ["select_tab", int(action[4:]) - 1]
    return {
        "zoom_in": ["zoom", 1],
        "zoom_out": ["zoom", -1],
        "open_terminal": ["open_terminal"],
        "reopen_terminal": ["reopen_terminal"],
        "new_session": ["new_session"],
        "previous_session": ["step_session", -1],
        "next_session": ["step_session", 1],
        "close_tab": ["close_tab"],
        "stop": ["stop"],
    }.get(action)

def _bind(shortcuts, chord, command):
    """The bindings with `chord` on `command`: a later binding of a chord replaces an earlier one."""
    return [k for k in shortcuts if k[0] != chord] + [[chord] + command]

def _tab_bindings(state, config):
    """The keys of the window and of the tab in front, before any card, picker or prompt adds its own."""
    shortcuts = []
    for chord, action in config.get("window_keys", WINDOW_KEYS).items():
        command = _window_command(action)
        if command:
            shortcuts.append([chord] + command)
    for chord in config.get("hide_mode_keys", HIDE_MODE_KEYS):
        shortcuts = _bind(shortcuts, chord, ["hide_mode"])
    count = state.get("tab_count", 0)
    if count:
        for chord, direction in config.get("tab_navigation", TAB_NAVIGATION).items():
            target = state["active_tab"] + direction
            target = target % count if config.get("tab_navigation_wrap", True) else max(0, min(target, count - 1))
            shortcuts = _bind(shortcuts, chord, ["select_tab", target])
        for chord, direction in config.get("tab_reorder", TAB_REORDER).items():
            shortcuts = _bind(shortcuts, chord, ["move_tab", direction])
    if state["tab"] == "dashboard":
        for chord in config.get("reload_dashboard_keys", RELOAD_DASHBOARD_KEYS):
            shortcuts = _bind(shortcuts, chord, ["reload_dashboard"])
    if state["tab"] == "ai":
        for chord, edge in config.get("prompt_selection_shortcuts", PROMPT_SELECTION_SHORTCUTS).items():
            shortcuts = _bind(shortcuts, chord, ["select_prompt", edge])
        if state["prompt_open"] and not state.get("account_picker_open"):
            for chord, kind in config.get("model_effort_keys", MODEL_EFFORT_KEYS).items():
                if kind in ["model", "effort"]:
                    shortcuts = _bind(shortcuts, chord, ["account_action", "picker:" + kind])
        for chord, command in config.get("account_shortcuts", {}).items():
            shortcuts = _bind(shortcuts, chord, ["account_command", command])
        for chord, command in config.get("account_picker_shortcuts", {}).items():
            if (config.get("centered_account_menu", False) and not state.get("account_picker_open") and
                not state.get("needs_sign_in") and command in ["previous", "next"]):
                command = "open"
            shortcuts = _bind(shortcuts, chord, ["account_picker", command])
    return shortcuts

# ---- Tabs and panels ------------------------------------------------------------------------------------------------

_BUILTINS = [
    {"id": "dashboards", "types": ["dashboard"], "closable": False},
    {"id": "ais", "types": ["ai"], "closable": False},
    {"id": "terminals", "types": ["terminal"], "closable": True},
]

def tab_groups(config, plugins):
    """The strip's groups in order: the layer's tab_groups, then a group for each type none of them takes."""
    groups = []
    by_id = {}
    assigned = {}
    for row in config.get("tab_groups", _BUILTINS):
        group = {
            "id": row["id"],
            "types": list(row.get("types", [])),
            "closable": row.get("closable", False),
            "accepts_from": row.get("accepts_from", []),
        }
        if group["id"] in by_id:
            fail("repeated tab group " + group["id"])
        groups.append(group)
        by_id[group["id"]] = group
        for t in group["types"]:
            assigned[t] = True
    declared = dict(by_id)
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

def _group_closable(state, groups):
    """Whether the tab in front closes: its group's rule, or its type's group before its first layout."""
    tab_type = state.get("type", "") if state["tab"] == "extension" else state["tab"]
    group = None
    assigned = None
    for candidate in groups:
        if candidate["id"] == state.get("group", ""):
            group = candidate
        if tab_type in candidate["types"]:
            assigned = candidate
    group = group if group != None else assigned
    return group, group["closable"] if group != None else False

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
    labels = config.get("tab_labels", {})
    return [(t["label"][:1].upper() + t["label"][1:]) if t["kind"] == "ai" else labels.get(t["kind"], t["label"]) for t in tabs]

def _phone(window, state, config):
    """The phone's form: a list of the tabs, or one tab full screen with the way back."""
    ui = state.get("ui", {})
    phone = config.get("phone", {})
    tabs = ui.get("tabs", [])
    kinds = phone.get("menu_kinds", ["dashboard", "ai", "terminal"])
    rank = {kind: i for i, kind in enumerate(kinds)}
    window["show_tabs"] = False
    window["reorder_tabs"] = False
    window["focus_prompt"] = False
    window["voice_mic"] = phone.get("voice", True)
    window["tab_titles"] = window.get("tab_titles") or _titles(tabs, config)
    window["voice_names"] = phone.get("voice_names", {})
    window["menu_tabs"] = sorted(range(len(tabs)), key = lambda i: (rank.get(tabs[i]["kind"], len(kinds)), i))
    rows = [{"title": PHONE_NEW_TERMINAL, "command": "open_terminal"}] if ui.get("terminals", False) else []
    window["menu_rows"] = rows + [{"title": PHONE_HIDE_MODE, "command": "hide_mode"}]
    if ui.get("menu", True):
        window["panels"] = ["menu"]
        return window
    panels = [p for p in window["panels"] if p != "status"]
    if state["tab"] == "ai" and state["has_status"]:
        panels.append("status")
    window["panels"] = (["back"] + panels)[:6]
    return window

# ---- What the settings become before the window draws with them -----------------------------------------------------

def clock_text(clock, config):
    """The header's clock for the person's calendar (app/engine/window_state.h, `clock`); "" shows none."""
    settings = config.get("clock", {})
    if not clock or not settings.get("visible", True):
        return ""
    weekdays = settings.get("weekdays", ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"])
    months = settings.get("months", ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"])
    hour = clock["hour"]
    def two(n):
        return ("0" if n < 10 else "") + str(n)
    values = {
        "weekday": weekdays[clock["weekday"]],
        "day": str(clock["day"]),
        "month": months[clock["month"] - 1],
        "year": str(clock["year"]),
        "hour12": str(hour % 12 or 12),
        "hour24": two(hour),
        "minute": two(clock["minute"]),
        "second": two(clock["second"]),
        "ampm": settings.get("am", "AM") if hour < 12 else settings.get("pm", "PM"),
    }
    text = settings.get("format", "{weekday} {day} {month} {hour12}:{minute} {ampm}")
    for key, value in values.items():
        text = text.replace("{" + key + "}", value)
    return text

def _transcript_style(config):
    style = dict(config.get("transcript_style", {}))
    if "scanner_curve" not in style:
        style["scanner_curve"] = [[0, 0], [0.5, 1], [1, 0]]
    if "scanner_motion" not in style:
        style["scanner_motion"] = "ease"
    if "reply_measure" not in style:
        style["reply_measure"] = 160   # characters a line of a reply holds at most
    return style

# A menu that drops from a tab is one shape with the tab's highlight; join False draws it as its own box.
_JOIN_DEFAULTS = {"join": True, "join_radius": 10}

def _account_menu(config):
    menu = dict(_JOIN_DEFAULTS)
    menu.update(config.get("account_menu", {}))
    return menu

# A modal is a question on a card: Enter answers it, Escape or a press outside leaves it, and it has no buttons. A
# declaration says only what differs from these; the layer rewords or adds one with `modals`, by id.
_MODAL_DEFAULTS = {
    "lines": [],
    "fields": [],
    "own_cue": False,
    "cancel_cue": True,
    "open_cue": False,
    "accept_cue": "confirm",
    "title_align": "center",
    "title_size": "large",
}

def modals(config):
    text = config.get("ui_text", {})
    declared = {
        "archive_session": {"title": ARCHIVE_SESSION, "action": "archive_session", "accept_cue": "select", "open_cue": True},
        "clear_session": {"title": CLEAR_SESSION, "action": "clear_session", "accept_cue": "select", "open_cue": True},
        "logout": {"title": fill(SIGN_OUT, sign_out = text.get("sign_out_title", "")), "action": "logout"},
        "server": {
            "title": text.get("server_description", ""),
            "fields": [{"kind": "address", "placeholder": text.get("server_placeholder", "")}],
            "action": "server",
            "title_size": "body",
        },
        "secret": {"title": SECRET_ASK, "fields": [{"kind": "secret"}], "action": "secret"},
        "vault": {"title": VAULT_TITLE, "lines": [VAULT_WHY], "action": "vault"},
        "vault_entry": {"title": VAULT_TITLE, "fields": [{"kind": "held"}], "action": "vault"},
    }
    for name, change in config.get("modals", {}).items():
        merged = dict(declared.get(name, {}))
        merged.update(change)
        declared[name] = merged
    out = {}
    for name, declaration in declared.items():
        modal = dict(_MODAL_DEFAULTS)
        modal.update(declaration)
        out[name] = modal
    return out

# ---- Cards, pickers and the prompt's keys ---------------------------------------------------------------------------

def _limit_offer(state, config, shortcuts):
    """The out-of-credits card's caption and two buttons, and the keys the buttons name."""
    offer = state["limit_offer"]
    account = offer["account"]
    model = offer["model"]
    model_name = LIMIT_MODEL_NAMES.get(model, model)
    if not offer["connected"]:
        return LIMIT_RECONNECTING, "", "", shortcuts
    if account and model:
        caption = fill(LIMIT_ACCOUNT_OR_MODEL, model = model_name)
    elif account:
        caption = LIMIT_ACCOUNT
    elif model:
        caption = fill(LIMIT_MODEL, model = model_name)
    else:
        caption = LIMIT_NOTHING
    keys = config.get("limit_choice_keys", {})
    help = help_config(config, state.get("platform", "macos"))
    def button(kind, words, **values):
        chord = keys.get(kind, LIMIT_CHOICE_KEYS[kind])
        return chord, fill(words, key = chord_label(chord, help["key_names"], help["pc"]), **values)
    account_button = ""
    model_button = ""
    if account:
        chord, account_button = button("account", LIMIT_ACCOUNT_BUTTON, account = account)
        if not state.get("account_picker_open"):
            shortcuts = _bind(shortcuts, chord, ["resolve_limit", "account"])
    if model:
        chord, model_button = button("model", LIMIT_MODEL_BUTTON, model = model_name)
        if not state.get("account_picker_open"):
            shortcuts = _bind(shortcuts, chord, ["resolve_limit", "model"])
    return caption, account_button, model_button, shortcuts

def _choice_picker(window, ui, config, kind, order, efforts, model):
    """The one selector: the model and effort pickers, and Load, the AI's archived sessions. Up and Down move the
    highlight, wrapping at the ends (ui_flags.selector_wrap)."""
    text = config.get("ui_text", {})
    wrap = config.get("ui_flags", {}).get("selector_wrap", True)
    if kind == "load":
        sessions = ui.get("archived", [])
        values = [row["id"] for row in sessions]
        texts = [row["label"] for row in sessions]
        selected = ui.get("choice_value")
        items = [{"text": text.get("load_title", "")}]
        if not values and ui.get("archived_end", False) and not ui.get("archived_failed", False):
            items.append({"text": text.get("load_empty", "")})
        wrap = wrap and ui.get("archived_end", False)   # until the whole list is here, Down stops at the last row held
    else:
        catalog = ui.get("catalog", {})
        values = order if kind == "model" else efforts
        current_effort = ui.get("effort") or catalog.get("default_efforts", {}).get(model)
        selected = ui.get("choice_value") or (model if kind == "model" else current_effort)
        targets = catalog.get("resolved", {}) if kind == "model" else {}
        names = catalog.get("labels", {}) if kind == "model" else {}
        texts = []
        for value in values:
            target = targets.get(value)
            name = names.get(value) or value
            texts.append(name + (" → " + target if target and target != name else ""))
        items = [{"text": PICKER_TITLES[kind]}]
        if not values:
            items.append({"text": PICKER_EMPTY})
    index = values.index(selected) if selected in values else 0
    for i, value in enumerate(values):
        items.append({"text": texts[i], "action": "choose:" + value, "selected": i == index})
    window["account_items"] = items
    window["panels"] = ["transcript", "account", "prompt"]
    window["shortcuts"] = [b for b in window["shortcuts"] if b[1] == "select_tab"]
    keys = {"Escape": "picker:close"}
    if kind != "load":
        # The picker's own key steps to its next choice, wrapping; the other picker's key changes to it.
        for chord, other in config.get("model_effort_keys", MODEL_EFFORT_KEYS).items():
            if other == kind and values:
                keys[chord] = "point:" + values[(index + 1) % len(values)]
            elif other in ["model", "effort"]:
                keys[chord] = "picker:" + other
    if values:
        n = len(values)
        up = values[(index - 1) % n] if wrap or index > 0 else values[index]
        down = values[(index + 1) % n] if wrap or index + 1 < n else values[index]
        keys.update({"ArrowUp": "point:" + up, "ArrowDown": "point:" + down, "Enter": "choose:" + values[index]})
    for chord, operation in keys.items():
        window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_action", operation])

def _choices(window, state, config):
    """An AI's open prompt: the pickers, the keys that open them from a typed command, and Tab's completions."""
    ui = state.get("ui", {})
    draft = ui.get("draft", "")
    words = draft.split()
    catalog = ui.get("catalog", {})
    models = catalog.get("models", {})
    order = [m for m in catalog.get("order", models.keys()) if m in models and m != "default"]
    model = ui.get("model")
    if not model or model == "default":
        model = order[0] if order else ""
    efforts = models.get(model, [])
    kind = ui.get("choice_kind", "")
    if (not kind and len(words) == 1 and words[0] in ["/model", "/effort"] and not window.get("account_items") and
        not state.get("account_picker_open")):
        for chord in send_chords(config):
            window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_action", "picker:" + words[0][1:]])
    if kind in ["model", "effort", "load"]:
        _choice_picker(window, ui, config, kind, order, efforts, model)
    completions = [("/model ", order), ("/effort ", efforts), ("/account ", ui.get("login_accounts", []))]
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

def _prompt_bindings(window, state, config):
    """An AI's open prompt with no picker over it: account keys, a selected reply, clearing, copying and find."""
    ui = state.get("ui", {})
    saved = ui.get("signed_in_accounts", [])
    current = ui.get("current", "")
    if saved and not ui.get("draft"):
        # No key switches accounts unless the layer binds one, and then on an empty prompt only.
        for chord, step in config.get("account_switch_keys", {}).items():
            if step in [-1, 1]:
                index = (saved.index(current) + step) % len(saved) if current in saved else (0 if step > 0 else -1)
                if saved[index] != current:
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_action", "switch:" + saved[index]])
    if ui.get("ai_selection"):
        for chord, op in config.get("output_selection_keys", OUTPUT_SELECTION_KEYS).items():
            window["shortcuts"] = _bind(window["shortcuts"], chord, ["output_selection", op])
    for chord in config.get("clear_draft_keys", CLEAR_DRAFT_KEYS):
        window["shortcuts"] = _bind(window["shortcuts"], chord, ["clear_composer"])
    for chord in config.get("copy_message_keys", COPY_MESSAGE_KEYS):
        window["shortcuts"] = _bind(window["shortcuts"], chord, ["copy_message"])
    # While the find bar is open its keys come last, so they win over holding, sending and Escape's other uses.
    for chord, op in config.get("find_keys", FIND_KEYS).items():
        if op == "open" or ui.get("find_open"):
            window["shortcuts"] = _bind(window["shortcuts"], chord, ["find", op])
    if ui.get("find_open"):
        window["shortcuts"] = [b for b in window["shortcuts"] if b[1] != "account_action" or not b[2].startswith("switch:")]
        for chord, op in config.get("find_bar_keys", FIND_BAR_KEYS).items():
            window["shortcuts"] = _bind(window["shortcuts"], chord, ["find", op])
        if "transcript" in window["panels"]:
            at = window["panels"].index("transcript")
            window["panels"] = window["panels"][:at] + ["find"] + window["panels"][at:]

def _ai_bindings(window, state, config):
    """The keys of an AI's tab, over the pickers' and the card's."""
    ui = state.get("ui", {})
    # The close key archives the session the tab shows.
    for chord, action in config.get("window_keys", WINDOW_KEYS).items():
        if action == "close_tab":
            window["shortcuts"] = _bind(window["shortcuts"], chord, ["archive_session"])
        elif action == "archived_sessions":
            window["shortcuts"] = _bind(window["shortcuts"], chord, ["archived_sessions"])
    if state["prompt_open"]:
        for chord, direction in config.get("transcript_scroll_keys", TRANSCRIPT_SCROLL_KEYS).items():
            taken = [b for b in window["shortcuts"] if b[0] == chord and b[1] in ["account_picker", "account_action", "account_command"]]
            if not taken:
                window["shortcuts"] = _bind(window["shortcuts"], chord, ["scroll_transcript", direction])
        if not state.get("account_picker_open") and not ui.get("choice_kind"):
            # /account opens the accounts, or switches to the one named after it, signed out too.
            if ui.get("draft", "").split()[:1] == ["/account"]:
                for chord in send_chords(config):
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_menu", "select"])
            if not window.get("account_items"):
                _prompt_bindings(window, state, config)
    if state.get("needs_sign_in") and ui.get("help_visible") and ui.get("dismissed") and not state.get("account_picker_open"):
        window["panels"] = ["transcript", "prompt"]
        window["account_items"] = []
    if ui.get("goal_active"):
        for chord in config.get("clear_draft_keys", CLEAR_DRAFT_KEYS):
            window["shortcuts"] = _bind(window["shortcuts"], chord, ["clear_composer"])

def window_answer(state, config):
    """Everything the window shows by rule for this state."""
    shortcuts = _tab_bindings(state, config)
    types = config.get("tab_types", [])
    groups = tab_groups(config, types)
    group, closable = _group_closable(state, groups)
    panels = _panels(state)
    caption = ""
    for plugin in types:
        if plugin.get("open"):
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
        caption = TAB_TYPE_GONE
        if group == None:
            closable = True
    account_button = ""
    model_button = ""
    offer = state.get("limit_offer")
    if state["tab"] == "ai" and offer and not offer["waiting"]:
        # A choice made closes the card at once; the server's answer comes after.
        panels = ["transcript", "limit_choice"]
        caption, account_button, model_button, shortcuts = _limit_offer(state, config, shortcuts)
    centered = config.get("centered_account_menu", False)
    if centered and state.get("needs_sign_in") and "account" in panels:
        shortcuts = _bind(shortcuts, "Escape", ["account_picker", "cancel"])
    if state.get("account_picker_open", False):
        if centered:
            panels = ["transcript", "account", "prompt"]
        for chord, command in config.get("account_picker_keys", ACCOUNT_PICKER_KEYS).items():
            shortcuts = _bind(shortcuts, chord, ["account_picker", command])
    ui = state.get("ui", {})
    words = ui.get("draft", "").split()
    window = {
        "sounds": config.get("sounds", {}),
        "ui_style": config.get("ui_style", {}),
        "ui_colors": config.get("ui_colors", {}),
        "dashboards": config.get("dashboards", {}),
        "ui_palette": config.get("ui_palette", {}),
        "ui_text": config.get("ui_text", {}),
        "ui_keys": ui_keys(config, state.get("platform", "macos")),
        "ui_flags": config.get("ui_flags", {}),
        "ui_fonts": config.get("ui_fonts", {}),
        "ui_scroll": config.get("ui_scroll", {}),
        "clock_text": clock_text(state.get("ui", {}).get("clock"), config),
        "clock": config.get("clock", {}),
        "message_card": config.get("message_card", {}),
        "transcript_style": _transcript_style(config),
        "centered_account_menu": centered,
        "sign_in_on_select": config.get("sign_in_on_select", False),
        "account_auto_label": config.get("account_auto_label", "auto"),
        "show_tabs": config.get("show_tabs", True),
        "reorder_tabs": config.get("reorder_tabs", True),
        "prompt_style": prompt_style(config),
        "tab_style": config.get("tab_style", {}),
        "notification_quiet_ais": config.get("notification_quiet_ais", []),
        "hide_when_apps_open": config.get("hide_when_apps_open", []),
        "account_menu": _account_menu(config),
        "modals": modals(config),
        "overlay_opacity": config.get("overlay_opacity", 1),
        "tab_groups": groups,
        "closable": closable,
        "shortcuts": shortcuts,
        "panels": panels,
        "tab_types": types,
        "label": caption,
        "limit_account_label": account_button,
        "limit_model_label": model_button,
        # Only observations may overtake a prompt whose files are still uploading.
        "prompt_query": len(words) == 1 and words[0] in ["/info", "/usage", "/name", "/model", "/effort", "/agents"],
        "prompt_command": nexus_command(ui.get("draft", ""), config),
        # This answer reads a draft that starts with neither "/" nor whitespace only as "not empty", so a keystroke
        # into such a draft needs no new answer. A script that reads more of the draft says False here.
        "draft_commands_only": all([c.startswith("/") for c in config.get("prompt_commands", NEXUS_COMMANDS)]),
        # A held key's repeats run nothing, but for the chords listed here.
        "repeating_keys": config.get("repeating_keys", []),
        "session_menu_passes": config.get("session_menu_passes", SESSION_MENU_PASSES),
        "terminal_undo_close_seconds": config.get("terminal_undo_close_seconds", 600),
        "terminal_undo_close_kept": config.get("terminal_undo_close_kept", 16),
    }
    if centered or config.get("tab_labels"):
        window["tab_titles"] = _titles(ui.get("tabs", []), config)
    if centered:
        window = describe_accounts(window, state, config)
    if state["tab"] == "ai":
        if state["prompt_open"]:
            _choices(window, state, config)
        _ai_bindings(window, state, config)
    if ui.get("idiom") == "phone":
        window = _phone(window, state, config)
    return window

# ---- A key pressed --------------------------------------------------------------------------------------------------

# The name of each command's argument in the action it becomes.
_ARGUMENT = {"select_tab": "index", "move_tab": "by", "zoom": "by", "step_session": "by"}

def _action(binding):
    action = {"do": binding[1]}
    if len(binding) > 2:
        action[_ARGUMENT.get(binding[1], "what")] = binding[2]
    return action

def _bound(shortcuts, chord, platform):
    for binding in shortcuts:
        if normal_chord(binding[0], platform) == chord:
            return binding
    return None

# What still runs while a card of rows (the accounts, or a picker) is up; it takes every other key.
_CARD_PASSES = ["select_tab", "account_action", "account_picker", "account_menu"]

def _session_menu_key(chord, repeated, binding, config, platform):
    """A key while the session menu is open. The menu is modal for keys: a binding it passes closes it and runs, a tab
    key carries it to the tab, its own keys move, pick or close, and every other key does nothing."""
    flags = config.get("ui_flags", {})
    if binding != None and binding[1] == "select_tab" and flags.get("session_menu_follows_tab_step", True):
        if repeated and chord not in [normal_chord(c, platform) for c in config.get("repeating_keys", [])]:
            return []
        return [dict(_action(binding), menu_follows = True)]
    if binding != None and binding[1] in config.get("session_menu_passes", SESSION_MENU_PASSES):
        if repeated:
            return []
        action = _action(binding)
        if action["do"] == "archive_session":
            action["lit"] = True   # the session lit in the menu, not the one the tab shows
        return [{"do": "menu_close"}, action]
    keys = ui_keys(config, platform)
    def is_key(name, or_command = False):
        # Enter and Escape answer the menu with Command still held too, as Command-Up and Down opened it.
        own = normal_chord(keys.get(name, ""), platform)
        return own != "" and (own == chord or (or_command and normal_chord("Command+" + own, platform) == chord))
    step = 0
    if binding != None and binding[1] == "step_session":
        step = binding[2]
    elif is_key("previous"):
        step = -1
    elif is_key("next"):
        step = 1
    if step != 0:
        if repeated and not flags.get("session_menu_repeats", True):
            return []
        return [{"do": "menu_step", "by": step, "wrap": flags.get("session_menu_wrap_sessions", True)}]
    if repeated:
        return []
    if is_key("confirm", True):
        return [{"do": "menu_pick"}]
    if is_key("dismiss", True):
        return [{"do": "menu_close"}]
    return []

def key_action(state, key, config):
    """A key pressed: `key` is {"chord": as normal_chord spells it, "repeated": a held key's repeat}. The actions it
    runs, in order; [] when the window takes it and does nothing; None when it is not the window's.

    A binding runs once for each press of its key. The send keys come after the bindings: their action is
    {"do": "prompt_key", "key": one of commands.star PROMPT_SEND_KEYS}, whose answer is prompt_key's.
    """
    platform = state.get("platform", "macos")
    chord = key["chord"]
    repeated = key.get("repeated", False)
    if not chord:
        return None
    window = window_answer(state, config)
    binding = _bound(window["shortcuts"], chord, platform)
    if state.get("session_menu_open", False):
        return _session_menu_key(chord, repeated, binding, config, platform)
    if window.get("account_items") and (binding == None or binding[1] not in _CARD_PASSES):
        return []
    if binding != None:
        if repeated and chord not in [normal_chord(c, platform) for c in window["repeating_keys"]]:
            return []
        action = _action(binding)
        if action["do"] == "step_session":
            action["wrap"] = window["ui_flags"].get("session_menu_wrap_sessions", True)
        return [action]
    if state["tab"] == "ai" and state["prompt_open"]:
        for name, sent in [("submit", "Enter"), ("queue", "Command+Enter"), ("force_send", "Command+Shift+Enter")]:
            if normal_chord(window["ui_keys"].get(name, ""), platform) == chord:
                return [] if repeated else [{"do": "prompt_key", "key": sent}]
    return None

# The actions the engine carries out from here today (app/engine/window_actions.cpp). A binding whose action is not here is
# left to the hand-drawn window, which has its own key for it, until the piece that owns it adds the action and its name.
_CARRIED_OUT = ["select_tab", "move_tab", "hide_mode", "account_action", "archived_sessions", "reload_dashboard", "zoom", "open_terminal", "reopen_terminal", "close_tab", "clear_composer"]

def window_action_acts(action):
    """Whether a chord bound to this window_keys action does something when it is pressed, or is of none the window knows."""
    command = _window_command(action)
    if command == None:
        return action == "archived_sessions" or action not in WINDOW_KEYS.values()
    return command[0] in _CARRIED_OUT + ["step_session", "stop"]

# The hand-drawn window's own fixed keys for an action above. Where the rules bind such a chord to something else, or to
# nothing, the window takes it, so that an unbound key does not act all the same.
_HELD = [
    command + option + control + shift
    for command in ["Command+", ""] for option in ["Option+", ""] for control in ["Control+", ""] for shift in ["Shift+", ""]
    if command or control
]
_HAND_DRAWN = {held + "H": "hide_mode" for held in _HELD}

# Its other fixed keys, the same way, over a conversation, whose prompt leaves them alone; on another tab they are a
# terminal's or a page's. window_find.star has the find keys and is asked first.
for _held in _HELD:
    _HAND_DRAWN[_held + "F"] = "find"
    _HAND_DRAWN[_held + "K"] = "quick_switcher"
    _HAND_DRAWN[_held + "N"] = "new_session"
    _HAND_DRAWN[_held + "T"] = "reopen_terminal" if "Shift+" in _held else "open_terminal"
    _HAND_DRAWN[_held + "W"] = "close_tab"

def _rules_state(state):
    """The rules' state from the window's sections (app/engine/window_state.h)."""
    strip = state.get("tabs", {})
    tabs = strip.get("tabs", [])
    ids = [t["id"] for t in tabs]
    at = ids.index(strip["selected"]) if strip.get("selected") in ids else 0
    kind = tabs[at].get("kind", "ai") if tabs else "empty"
    return {
        "tab": kind,
        "active_tab": at,
        "tab_count": len(tabs),
        "prompt_open": kind == "ai" and bool(state.get("session", {}).get("id")),
        "has_status": False,
        "platform": state.get("window", {}).get("platform", "macos"),
        "ui": {
            # The draft's words are not in the state: whether there are any is.
            "draft": "" if state.get("prompt", {}).get("empty", True) else "-",
            # Under the Disconnected card the bar is out of reach: Escape there hides the window.
            "find_open": state.get("find", {}).get("open", False) and not state.get("link", {}).get("holds"),
            # A goal keeps Command-Backspace even when the prompt is not the field in front.
            "goal_active": bool(state.get("session", {}).get("goal", "")),
        },
    }

def _dismiss_chord(config, platform):
    return normal_chord(ui_keys(config, platform).get("dismiss", ""), platform)

def arrow_step(state, key, layer = {}):
    """The place of the tab that the window's own key on this arrow ("ArrowLeft" or "ArrowRight") goes to, None for none: the
    first binding on it that selects a tab, whatever its modifiers (v1.0.80: src/view.cpp strip)."""
    rules = _rules_state(state)
    for binding in _tab_bindings(rules, client_config(layer)):
        if binding[1] == "select_tab" and normal_chord(binding[0], rules["platform"]).split("+")[-1] == key:
            return binding[2]
    return None

def event(state, event, layer = {}):
    """The actions of a key press (window.star event), [] for one that is not this module's."""
    if event["kind"] != "key" or state.get("menu", {}).get("open", "") not in ["", "session"] or state.get("modal", {}).get("open"):
        return []
    rules = _rules_state(state)
    config = client_config(layer)
    chord = event["chord"]
    if (chord and chord == _dismiss_chord(config, rules["platform"]) and rules["tab"] != "terminal" and
        not rules["ui"]["find_open"] and not state.get("menu", {}).get("open")):
        # Nothing is open that it would back out of: it hides the overlay. A terminal has its own Escape.
        return [{"do": "none" if event["repeat"] else "hide_window"}]
    binding = _bound(_tab_bindings(rules, config), chord, rules["platform"]) if chord else None
    if binding == None and chord and (rules["prompt_open"] or rules["ui"].get("goal_active")):
        # An AI's own keys that are not on the strip: the archived list, and clearing the prompt.
        own = _bound(window_answer(rules, config)["shortcuts"], chord, rules["platform"])
        binding = own if own != None and own[1] in ["archived_sessions", "clear_composer"] else None
    if binding != None and rules["tab"] == "ai" and binding[1] in ["step_session", "stop"]:
        return []   # session_key's, which the engine asks next
    if (chord in _HAND_DRAWN and (binding == None or binding[1] != _HAND_DRAWN[chord]) and
        (rules["tab"] == "ai" or _HAND_DRAWN[chord] == "hide_mode")):
        return [{"do": "none"}]
    if binding == None or binding[1] not in _CARRIED_OUT:
        return []
    actions = key_action(rules, {"chord": chord, "repeated": event["repeat"]}, config)
    if not actions:
        return [{"do": "none"}]
    tabs = state["tabs"]["tabs"]
    action = actions[0]
    if action["do"] not in _CARRIED_OUT:
        return []   # a card or a picker has the chord
    if action["do"] == "archived_sessions":
        return open_picker("load")
    if action["do"] == "account_action":
        what, _, kind = action["what"].partition(":")
        return open_picker(kind) if what == "picker" and kind != "close" else [{"do": "none"}]
    if action["do"] == "zoom":
        steps = text_steps(state, config, action["by"])
        return [{"do": "zoom", "steps": steps}] if steps != text_steps(state, config) else [{"do": "none"}]
    if action["do"] == "close_tab" and rules["tab"] != "terminal":
        return []   # an AI's page or a session: the hand-drawn window's still
    if action["do"] == "select_tab":
        # A number with no tab does nothing, nor does the number of the tab already in front.
        # But for a dashboard's: chosen again, it goes back to its own address (v1.0.80: src/view.cpp select).
        front = action["index"] == rules["active_tab"]
        if action["index"] >= len(tabs) or (front and not tabs[action["index"]].get("url")):
            return [{"do": "none"}]
        return [{"do": "select_tab", "id": tabs[action["index"]]["id"]}]
    if action["do"] == "move_tab":
        # One place along; at its group's end it stays, unless the next group accepts it (v1.0.80: src/model.cpp move_tab).
        groups = tab_groups(config, [])
        layout = state["tabs"].get("layout", [])
        shown = placed(tabs, layout, groups)
        ids = [t["id"] for t in shown]
        at = ids.index(state["tabs"]["selected"]) if state["tabs"].get("selected") in ids else -1
        to = at + action["by"]
        if at < 0 or to < 0 or to >= len(ids) or not accepts(groups, shown[at]["group"], shown[to]["group"]):
            return [{"do": "none"}]
        group = shown[to]["group"]
        rest = [t["id"] for t in shown if t["group"] == group and t["id"] != ids[at]]
        place = rest.index(ids[to]) + (1 if action["by"] > 0 else 0)
        return move(shown, layout, ids[at], group, place)
    return actions

# ---- The pickers ------------------------------------------------------------------------------------------------------

def _once(values):
    return [v for v in {v: True for v in values} if v]

def picker_state(state):
    """The rules' state with the picker that is open: `state["picker"]` is {"kind", "value" (the row lit, "" for the one it
    opens on), "model", "effort", "catalog", "archived", "archived_end", "archived_failed"}, as v1's ui state has them."""
    rules = _rules_state(state)
    picker = state.get("picker", {})
    ui = dict(rules["ui"])
    ui.update({"choice_kind": picker.get("kind", ""), "choice_value": picker.get("value", "")})
    for name in ["model", "effort", "catalog", "archived", "archived_end", "archived_failed"]:
        if name in picker:
            ui[name] = picker[name]
    catalog = ui.get("catalog")
    if catalog:
        # A row is known by its value: a harness that names one twice, or one with no name, has it shown once or not at all.
        ui["catalog"] = dict(catalog, order = _once(catalog.get("order", [])),
                             labels = dict(catalog_labels(catalog), **catalog.get("labels", {})),
                             models = {name: _once(efforts) for name, efforts in catalog.get("models", {}).items()})
    unnamed = session_unnamed()
    ui["archived"] = [dict(row, label = row["label"] or unnamed) for row in ui.get("archived", [])]
    rules["ui"] = ui
    return rules

# ---- The session menu's keys, as its element takes them -----------------------------------------------------------------

def session_menu_chords(state, config):
    """The chords of the session menu on the selected tab, by what they do (app/window_prax/elements/drop_menu.h, "keys"):
    the same rules as _session_menu_key's, given once so that a press needs no call. `state` is the window's."""
    rules = _rules_state(state)
    platform = rules["platform"]
    flags = config.get("ui_flags", {})
    passes = config.get("session_menu_passes", SESSION_MENU_PASSES)
    out = {"open_previous": [], "open_next": [], "previous": [], "next": [], "confirm": [], "dismiss": [], "carry": [], "pass": []}
    for binding in window_answer(rules, config)["shortcuts"]:
        chord = normal_chord(binding[0], platform)
        if chord == "":
            continue
        if binding[1] == "select_tab" and flags.get("session_menu_follows_tab_step", True):
            out["carry"].append(chord)
        elif binding[1] in passes:
            out["pass"].append(chord)
        elif binding[1] == "step_session":
            out["open_previous" if binding[2] < 0 else "open_next"].append(chord)
    keys = ui_keys(config, platform)
    for name in ["previous", "next", "confirm", "dismiss"]:
        own = normal_chord(keys.get(name, ""), platform)
        if own == "":
            continue
        out[name].append(own)
        if name in ["confirm", "dismiss"]:
            # Enter and Escape answer the menu with Command still held too, as Command-Up and Down opened it.
            out[name].append(normal_chord("Command+" + own, platform))
    return out

def archive_chord(state, chord, config):
    """Whether `chord` archives a session on the selected tab."""
    rules = _rules_state(state)
    binding = _bound(window_answer(rules, config)["shortcuts"], chord, rules["platform"])
    return binding != None and binding[1] == "archive_session"

# ---- The session menu's keys, for the window that is not drawn by these rules yet -------------------------------------

_SESSION_ACTIONS = ["step_session", "menu_step", "menu_pick", "menu_close", "stop"]

# What goes on under the Disconnected card: the tab keys, a terminal opened, a tab closed, and a stop, which always goes
# (v1.0.80 src/frame_host.cpp disconnectedPasses). Escape too, which is no binding.
_LOST_PASSES = ["select_tab", "open_terminal", "reopen_terminal", "close_terminal", "close_tab", "archive_session", "stop"]

def lost_key_passes(state, chord, layer = {}):
    """Whether a key goes on to the window while the server is lost and its card stands over the tab in front."""
    rules = _rules_state(state)
    if chord == "Escape":
        return True
    binding = _bound(_tab_bindings(rules, client_config(layer)), chord, rules["platform"]) if chord else None
    return binding != None and binding[1] in _LOST_PASSES

def _ai_state(platform, menu_open = False):
    return {"tab": "ai", "active_tab": 0, "tab_count": 1, "prompt_open": True, "has_status": False, "platform": platform,
            "session_menu_open": menu_open}

def key_chords(layer = {}, platform = "macos"):
    """Every chord the engine must ask about while no menu is open: {"window": event's, "session": session_key's}. It asks
    for them once for each layer and script version, so that typing runs no rule. The whole answer is made here for each
    kind of tab, so a layer the rules cannot read fails here, and the engine keeps the last one they could."""
    config = client_config(layer)
    window = list(_HAND_DRAWN)
    for chord in prompt_chords(layer, platform):   # window_prompt.star event's
        if chord and chord not in window:
            window.append(chord)
    session = []
    dismiss = _dismiss_chord(config, platform)
    if dismiss and dismiss not in window:
        window.append(dismiss)
    for kind in ["ai", "terminal", "dashboard"]:
        state = dict(_ai_state(platform), tab = kind, tab_count = 2, prompt_open = kind == "ai")
        for binding in window_answer(state, config)["shortcuts"] + _tab_bindings(state, config):
            chord = normal_chord(binding[0], platform)
            if binding[1] in _CARRIED_OUT and chord and chord not in window:
                window.append(chord)
            if binding[1] in ["step_session", "stop"] and chord and chord not in session:
                session.append(chord)
    window += [chord for chord in find_chords(config, platform) if chord not in window]
    return {"window": window, "session": session}

def session_key(chord, repeated, menu_open, modal_open, layer = {}, platform = "macos"):
    """What a key does to the session menu or the running turn on an AI's tab: one action, {"do": "none"} for a key
    taken that does nothing, or None for a key that is not theirs (the engine's window handles it). While a card or
    another menu is open the session's chords are taken and do nothing."""
    config = client_config(layer)
    state = _ai_state(platform, menu_open)
    binding = _bound(window_answer(state, config)["shortcuts"], chord, platform)
    own = binding != None and binding[1] in ["step_session", "stop"]
    if menu_open:
        keys = ui_keys(config, platform)
        for name in ["previous", "next", "confirm", "dismiss"]:
            menu_key = normal_chord(keys.get(name, ""), platform)
            own = own or (menu_key != "" and chord in [menu_key, normal_chord("Command+" + menu_key, platform)])
    if not own:
        return None
    actions = key_action(state, {"chord": chord, "repeated": repeated}, config)
    if modal_open or not actions or actions[-1]["do"] not in _SESSION_ACTIONS:
        return {"do": "none"}
    return dict(actions[-1], close_menu = len(actions) > 1)   # a binding the menu passes closes it first

# ---- v1's one entry ---------------------------------------------------------------------------------------------------

def handle(event, state, config):
    """v1's handle(event, state, config), which the recorded answers of v1.0.80 are compared through."""
    if event == "quote_width":
        return config.get("quote_style", {}).get("outline_width", 3)
    if event == "quote_marks":
        return config.get("quote_style", {}).get("show_marks", False)
    if event == "help":
        return help_sheet(config, state.get("platform", "macos"), state.get("version", ""))
    if event == "overlay":
        return config.get("overlay_hotkey", OVERLAY_HOTKEY)
    if event == "lock":
        return {"idle_minutes": config.get("lock_idle_minutes", 10)}
    if event == "window":
        return window_answer(state, config)
    if event == "prompt_key":
        return prompt_key(state, config)
    return []

# Every key a test below presses, bound here and not by the shipped maps: changing a shipped key fails no test.
_TEST_LAYER = {
    "window_keys": {
        "Command+2": "tab_2", "Command+3": "tab_3", "Command+W": "close_tab", "Command+N": "new_session",
        "Command+T": "open_terminal", "Command+ArrowUp": "previous_session", "Command+ArrowDown": "next_session",
        "Command+Escape": "stop", "Command+=": "zoom_in", "Command+-": "zoom_out",
    },
    "tab_navigation": {"Command+ArrowLeft": -1},
    "tab_navigation_wrap": True,
    "session_menu_passes": ["new_session", "archive_session", "select_tab"],
    "repeating_keys": [],
    "ui_keys": {
        "submit": "Enter", "queue": "Command+Enter", "previous": "ArrowUp", "next": "ArrowDown", "confirm": "Enter",
        "dismiss": "Escape",
    },
    "ui_flags": {
        "session_menu_repeats": True, "session_menu_wrap_sessions": True, "session_menu_follows_tab_step": True,
        "selector_wrap": True,
    },
}

def test_keys_by_state():
    config = client_config(_TEST_LAYER)
    ai = {"tab": "ai", "active_tab": 0, "tab_count": 3, "prompt_open": True, "has_status": False}
    terminal = dict(ai, tab = "terminal", prompt_open = False)
    menu = dict(ai, session_menu_open = True)
    for what, state, chord, repeated, want in [
        ("a tab number", ai, "Command+2", False, [{"do": "select_tab", "index": 1}]),
        ("a held tab number", ai, "Command+2", True, []),
        ("left wraps", ai, "Command+ArrowLeft", False, [{"do": "select_tab", "index": 2}]),
        ("close on an AI", ai, "Command+W", False, [{"do": "archive_session"}]),
        ("close on a terminal", terminal, "Command+W", False, [{"do": "close_tab"}]),
        ("typing", ai, "A", False, None),
        ("Enter in the prompt", ai, "Enter", False, [{"do": "prompt_key", "key": "Enter"}]),
        ("a held Enter", ai, "Enter", True, []),
        ("Enter in a shell", terminal, "Enter", False, None),
        ("down opens the menu", ai, "Command+ArrowDown", False, [{"do": "step_session", "by": 1, "wrap": True}]),
        ("down in the menu", menu, "ArrowDown", True, [{"do": "menu_step", "by": 1, "wrap": True}]),
        ("Enter in the menu", menu, "Command+Enter", False, [{"do": "menu_pick"}]),
        ("Escape in the menu", menu, "Command+Escape", False, [{"do": "menu_close"}]),
        ("a new session from the menu", menu, "Command+N", False, [{"do": "menu_close"}, {"do": "new_session"}]),
        ("a tab key in the menu", menu, "Command+3", False, [{"do": "select_tab", "index": 2, "menu_follows": True}]),
        ("archive from the menu", menu, "Command+W", False, [{"do": "menu_close"}, {"do": "archive_session", "lit": True}]),
        ("a new terminal in the menu", menu, "Command+T", False, []),
        ("typing in the menu", menu, "A", False, []),
    ]:
        got = key_action(state, {"chord": chord, "repeated": repeated}, config)
        if got != want:
            fail(what + ": " + str(got) + ", not " + str(want))

def test_event():
    tabs = [{"id": "7", "kind": "dashboard"}, {"id": "8", "kind": "ai"}, {"id": "9", "kind": "ai"}]
    state = {"window": {"platform": "linux"}, "tabs": {"tabs": tabs, "selected": "8"}, "session": {"id": "31"},
             "prompt": {"empty": False}, "menu": {"open": ""}, "modal": {"open": ""}, "find": {"open": False}}
    layer = dict(_TEST_LAYER, tab_reorder = {"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1}, hide_mode_keys = ["Command+H"], ui_style = {"zoom_step": 0.5, "zoom_min": 1, "zoom_max": 2, "default_zoom_desktop": 1})
    for chord, repeat, want in [
        ("Command+3", False, [{"do": "select_tab", "id": "9"}]),
        ("Command+3", True, [{"do": "none"}]),
        ("Command+2", False, [{"do": "none"}]),
        ("Command+9", False, []),
        ("Command+ArrowLeft", False, [{"do": "select_tab", "id": "7"}]),
        ("Command+Shift+PageDown", False, [{"do": "move_tab", "id": "8", "to": 1, "strip": ["8", "9"]}]),
        ("Command+Shift+PageUp", False, [{"do": "none"}]),
        ("Command+H", False, [{"do": "hide_mode"}]),
        ("Command+Backspace", False, [{"do": "clear_composer"}]),
        ("Command+Delete", False, [{"do": "clear_composer"}]),
        ("Command+Backspace", True, [{"do": "none"}]),
        ("Command+=", False, [{"do": "zoom", "steps": 1}]),
        ("Command+-", False, [{"do": "none"}]),
        ("Command+N", False, []),
        ("Command+ArrowDown", False, []),
        ("Escape", False, [{"do": "hide_window"}]),
        ("Escape", True, [{"do": "none"}]),
        ("A", False, []),
        ("", False, []),
    ]:
        got = event(state, {"kind": "key", "chord": chord, "repeat": repeat}, layer)
        if got != want:
            fail(chord + ": " + str(got) + ", not " + str(want))
    escape = {"kind": "key", "chord": "Escape", "repeat": False}
    for what, open in [
        ("a menu", {"menu": {"open": "session"}}),
        ("a card", {"modal": {"open": "archive"}}),
        ("the find bar", {"find": {"open": True}}),
        ("a terminal", {"tabs": {"tabs": tabs + [{"id": "10", "kind": "terminal"}], "selected": "10"}}),
    ]:
        if event(dict(state, **open), escape, layer) != []:
            fail("Escape is " + what + "'s, and hides nothing")
    for chord in ["Control+F", "Command+Shift+F", "Control+W", "Command+Shift+W", "Control+T", "Command+K"]:
        if event(state, {"kind": "key", "chord": chord, "repeat": False}, layer) != [{"do": "none"}]:
            fail(chord + " is bound to nothing, and does nothing")
        if chord not in key_chords(layer, "linux")["window"]:
            fail("the engine asks about " + chord)
    if event(state, {"kind": "key", "chord": "Command+W", "repeat": False}, layer) != []:
        fail("a bound one is the hand-drawn window's to carry out")
    if event(dict(state, tabs = {"tabs": tabs + [{"id": "10", "kind": "terminal"}], "selected": "10"}),
             {"kind": "key", "chord": "Control+W", "repeat": False}, layer) != []:
        fail("Control+W is a terminal's own")
    lost = dict(state, find = {"open": True}, link = {"ready": False, "holds": True})
    if event(lost, escape, layer) != [{"do": "hide_window"}]:
        fail("under the Disconnected card Escape hides the window, and closes no find bar")
    if "Escape" not in key_chords(layer, "linux")["window"]:
        fail("the engine asks about Escape")
    if event(state, {"kind": "key", "chord": "Command+H", "repeat": False}, dict(layer, hide_mode_keys = [])) != [{"do": "none"}]:
        fail("a key unbound from hide mode does nothing, the hand-drawn window's own too")
    if event(state, {"kind": "key", "chord": "Control+H", "repeat": False}, dict(layer, window_keys = {"Control+H": "stop"})) != []:
        fail("a stop on one of the hand-drawn keys is the stop")
    if event(dict(state, menu = {"open": "account"}), {"kind": "key", "chord": "Command+3", "repeat": False}, layer) != []:
        fail("an open menu's keys are not these")
    if event(dict(state, menu = {"open": "session"}), {"kind": "key", "chord": "Command+3", "repeat": False}, layer) != [{"do": "select_tab", "id": "9"}]:
        fail("a tab key the session menu lets by selects its tab")

def test_the_pickers_keys():
    state = {"window": {"platform": "linux"}, "tabs": {"tabs": [{"id": "8", "kind": "ai"}, {"id": "9", "kind": "dashboard"}], "selected": "8"},
             "session": {"id": "31"}, "prompt": {"empty": False}, "find": {"open": False}}
    layer = dict(_TEST_LAYER, model_effort_keys = {"Command+M": "model", "Command+E": "effort"}, window_keys = {"Command+L": "archived_sessions"})
    def press(chord, repeat = False, of = state):
        return event(of, {"kind": "key", "chord": chord, "repeat": repeat}, layer)
    for chord, kind in [("Command+M", "model"), ("Command+E", "effort"), ("Command+L", "load")]:
        if press(chord) != [{"do": "picker_open", "kind": kind}, {"do": "sound", "cue": "dialog"}]:
            fail(chord + ": " + str(press(chord)))
        if press(chord, True) != [{"do": "none"}]:
            fail("a held key opens it once")
        if chord not in key_chords(layer, "linux")["window"]:
            fail("the engine asks about " + chord)
        if press(chord, of = dict(state, session = {}, tabs = dict(state["tabs"], selected = "9"))) != []:
            fail("off an AI's tab " + chord + " is not bound")

def test_session_menu_chords():
    state = {"window": {"platform": "linux"}, "tabs": {"tabs": [{"id": "8", "kind": "ai"}, {"id": "9", "kind": "ai"}, {"id": "10", "kind": "ai"}], "selected": "8"},
             "session": {"id": "31"}, "prompt": {"empty": False}, "find": {"open": False}}
    layer = dict(_TEST_LAYER, tab_navigation = {"Command+ArrowLeft": -1}, tab_reorder = {}, hide_mode_keys = [])
    keys = session_menu_chords(state, client_config(layer))
    want = {
        "open_previous": ["Command+ArrowUp"], "open_next": ["Command+ArrowDown"], "previous": ["ArrowUp"], "next": ["ArrowDown"],
        "confirm": ["Enter", "Command+Enter"], "dismiss": ["Escape", "Command+Escape"],
        "carry": ["Command+2", "Command+3", "Command+ArrowLeft"], "pass": ["Command+N", "Command+W"],
    }
    if {k: sorted(v) for k, v in keys.items()} != {k: sorted(v) for k, v in want.items()}:
        fail("the session menu's chords: " + str(keys))
    flags = dict(_TEST_LAYER["ui_flags"], session_menu_follows_tab_step = False)
    keys = session_menu_chords(state, client_config(dict(layer, ui_flags = flags)))
    if keys["carry"] or "Command+2" not in keys["pass"]:
        fail("tab keys that do not carry the menu close it")
    keys = session_menu_chords(dict(state, session = {"id": "31"}), client_config(dict(layer, window_keys = {"Command+J": "next_session"})))
    if keys["open_next"] != ["Command+J"] or keys["open_previous"]:
        fail("a rebound session key opens the menu")

def test_a_card_takes_the_keys():
    config = client_config(_TEST_LAYER)
    state = {"tab": "ai", "active_tab": 0, "tab_count": 2, "prompt_open": True, "has_status": False,
             "ui": {"choice_kind": "effort", "model": "m", "effort": "low", "catalog": {"order": ["m"], "models": {"m": ["low", "high"]}}}}
    for chord, want in [
        ("ArrowDown", [{"do": "account_action", "what": "point:high"}]),
        ("Command+2", [{"do": "select_tab", "index": 1}]),
        ("Command+T", []),
        ("A", []),
        ("Command+Enter", []),
    ]:
        got = key_action(state, {"chord": chord}, config)
        if got != want:
            fail(chord + " with a picker open: " + str(got))

def test_session_key():
    for what, args, want in [
        ("down", ["Command+ArrowDown", False, False, False, _TEST_LAYER], {"do": "step_session", "by": 1, "wrap": True}),
        ("held down", ["Command+ArrowDown", True, False, False, _TEST_LAYER], {"do": "none"}),
        ("under a card", ["Command+ArrowDown", False, False, True, _TEST_LAYER], {"do": "none"}),
        ("stop", ["Command+Escape", False, False, False, _TEST_LAYER], {"do": "stop"}),
        ("Escape in the menu", ["Escape", False, True, False, _TEST_LAYER], {"do": "menu_close"}),
        ("arrows with no menu", ["ArrowDown", False, False, False, _TEST_LAYER], None),
        ("another window key in the menu", ["Command+N", False, True, False, _TEST_LAYER], None),
        ("overridden by find", ["Command+U", False, False, False, {"window_keys": {"Command+U": "next_session"}, "find_keys": {"Command+U": "open"}}], None),
        ("a stop the menu passes", ["Command+Escape", False, True, False, dict(_TEST_LAYER, session_menu_passes = ["stop"])], {"do": "stop", "close_menu": True}),
        ("rebound", ["Command+J", False, False, False, {"window_keys": {"Command+J": "next_session"}}], {"do": "step_session", "by": 1, "wrap": True}),
        ("unbound", ["Command+ArrowDown", False, False, False, {"window_keys": {"Command+J": "next_session"}}], None),
    ]:
        got = session_key(*args)
        if want != None and "close_menu" not in want:
            want = dict(want, close_menu = False) if want["do"] != "none" else want
        if got != want:
            fail(what + ": " + str(got) + ", not " + str(want))

def test_a_dashboards_own_number_takes_it_home():
    tabs = [{"id": "7", "kind": "dashboard", "url": "http://a.test/"}, {"id": "8", "kind": "dashboard"}]
    layer = {"window_keys": {"Command+1": "tab_1", "Command+2": "tab_2"}}
    for chord, selected, want in [("Command+1", "7", [{"do": "select_tab", "id": "7"}]), ("Command+2", "8", [{"do": "none"}])]:
        state = {"tabs": {"tabs": tabs, "selected": selected}}
        got = event(state, {"kind": "key", "chord": chord, "repeat": False}, layer)
        if got != want:
            fail(chord + ": " + repr(got))
