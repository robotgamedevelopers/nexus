"""/help: the sheet as data, made from the live tables and bindings, so a key rebound in the layer shows rebound.

help_sheet(config, platform, version) gives its title, intro, close hint, sections of groups of rows, and the layout and
colours it is drawn with. A row goes in the group that names its id (help.groups); one no group names goes in a last
group, more_title. Everything here can be replaced by the layer's `help` (docs/ui-configuration.md, "The help sheet").
v1.0.80: policy/rules/client/window.star help_sheet. The words are in window_words.star.
"""

load("scripts/views/commands.star", "command_help_rows")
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
    "TAB_NAVIGATION",
    "TAB_REORDER",
    "TRANSCRIPT_SCROLL_KEYS",
    "WINDOW_KEYS",
    "client_config",
    "mac_mode",
    "pc_keys",
    "ui_keys",
)
load(
    "scripts/views/window_words.star",
    "DOUBLE_CLICK",
    "HELP_CLOSE",
    "HELP_INTRO",
    "HELP_INTRO_HOLD",
    "HELP_INTRO_SEND",
    "HELP_KEY_NAMES",
    "HELP_KEY_NAMES_PC",
    "HELP_MORE",
    "HELP_PC_SHIFTED",
    "HELP_ROWS",
    "HELP_TITLE",
    "HELP_VERSION",
    "fill",
)

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

_HELP_SECTIONS = [
    {"id": "all", "title": ""},
]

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
    {"title": "Model and account", "items": ["/account", "/model", "/effort", "/logout", "/usage", "/agents", "/info"]},
]

# Sizes are points at the reference window, scaled with the window between min_scale and max_scale; every other length is
# in ems of the row text. As many columns as fit, up to max_columns; the groups flow down them in order, balanced.
_HELP_LAYOUT = {
    "reference_width": 1728, "reference_height": 1117, "min_scale": 0.8, "max_scale": 1.5,
    "title_size": 26, "intro_size": 20, "section_size": 23, "heading_size": 20, "key_size": 20, "text_size": 20,
    "title_weight": 700, "section_weight": 700, "heading_weight": 700, "key_weight": 600, "text_weight": 400,
    "line_height": 1.35, "row_gap": 0.25, "heading_gap": 0.35, "group_gap": 1.0, "section_gap": 0.5,
    "intro_gap": 1.1, "margin": 1.3, "column_gap": 2.0, "key_gap": 0.8, "max_columns": 3,
    "pill_padding_x": 0.42, "pill_padding_y": 0.08, "pill_radius": 0.32, "pill_gap": 0.35,
    "banner_max_height": 0.2, "banner_min_height": 5, "banner_word_left": 0.031, "banner_word_right": 0.37,
    "banner_keep": 0.1, "banner_fade_left": 0.025, "banner_fade_right": 0.16, "banner_fade_top": 0.14,
    "banner_fade_bottom": 0.38, "banner_gap": 0.5,
}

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

def help_config(config, platform = "macos"):
    help = config.get("help", {})
    out = {
        "pc": pc_keys(platform),
        "title": help.get("title", HELP_TITLE),
        "intro": help.get("intro", ""),
        "close_text": help.get("close_text", HELP_CLOSE),
        "version_format": help.get("version_format", HELP_VERSION),
        "more_title": help.get("more_title", HELP_MORE),
        "banner": help.get("banner", False),
        "dim": help.get("dim", 0.5),
        "sections": help.get("sections", _HELP_SECTIONS),
        "groups": help.get("groups", _HELP_GROUPS),
    }
    key_names = HELP_KEY_NAMES_PC if out["pc"] else HELP_KEY_NAMES
    for name, defaults in [("layout", _HELP_LAYOUT), ("colors", _HELP_COLORS), ("key_names", key_names)]:
        merged = dict(defaults)
        merged.update(help.get(name, {}))
        out[name] = merged
    return out

def chord_label(chord, names, pc = False):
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
            key = HELP_PC_SHIFTED.get(key, key)
        return "+".join([names.get(m, m) for m in held] + [names.get(key, key.upper() if len(key) == 1 else key)])
    symbols = "".join([names.get(m, m) for m in mods.split("+") if m])
    name = names.get(key, key.upper() if len(key) == 1 else key)
    if symbols and len(name) > 1 and name[0].isalpha():
        return symbols + " " + name
    return symbols + name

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
    out = {}
    for chord, value in keys.items():
        out.setdefault(str(value), []).append(chord)
    return out

# Rows left out because anyone who has used a chat app, a browser or a terminal expects them, or because they mean
# something only while a card that names its own keys is up. They stay bound; help.unlisted replaces the list.
_HELP_UNLISTED = [
    "picker", "complete", "limit_account", "limit_model", "scroll_page", "find_open",
    "find_next", "find_previous", "find_bar_step", "find_bar_close", "select_edge", "word_move", "word_delete",
    "line_move", "clipboard", "remove_attachment", "zoom_in", "zoom_out", "hide_app", "select_message",
    "quote_selected", "copy_message", "/restart", "/close", "/quit",
]

def _help_key_rows(config, names, pc = False, platform = "macos"):
    rows = []
    def row(id, chords, text = None, keys = None):
        chords = [c for c in chords if c]
        if not chords and keys == None:
            return
        labels = []
        for label in (keys if keys != None else [chord_label(c, names, pc) for c in chords]):
            if label not in labels:
                labels.append(label)
        rows.append({"id": id, "keys": labels, "chords": chords, "text": text if text != None else HELP_ROWS[id]})
    own = ui_keys(config, platform)
    submit = own.get("submit", "Enter")
    queue = own.get("queue", "Command+Enter")
    dismiss = own.get("dismiss", "Escape")
    hotkey = config.get("overlay_hotkey", OVERLAY_HOTKEY)
    if config.get("hold_on_enter", False):
        row("send_now", [queue], HELP_ROWS["send_queue"])
        row("force_send", [own.get("force_send", "Command+Shift+Enter")])
        row("hold", [submit])
    else:
        row("send_now", [submit], HELP_ROWS["send_prompt"])
        row("hold", [queue])
    window_keys = _by_value(config.get("window_keys", WINDOW_KEYS))
    row("stop", window_keys.get("stop", []))
    row("escape", [dismiss])
    row("overlay", [hotkey.get("modifiers", "Command") + "+" + _code_key(hotkey.get("code", "Backquote"))])
    for chord, kind in config.get("model_effort_keys", MODEL_EFFORT_KEYS).items():
        if kind in ["model", "effort"]:
            row(kind, [chord])
    switch = _by_value(config.get("account_switch_keys", {}))
    row("account_switch", switch.get("-1", []) + switch.get("1", []))
    picker = config.get("account_picker_keys", ACCOUNT_PICKER_KEYS)
    row("picker", list(picker.keys()))
    row("complete", ["Tab"])
    limits = config.get("limit_choice_keys", LIMIT_CHOICE_KEYS)
    row("limit_account", [limits.get("account", "")])
    row("limit_model", [limits.get("model", "")])
    for chord, command in config.get("account_shortcuts", {}).items():
        row("account_shortcut", [chord], fill(HELP_ROWS["account_shortcut"], command = command))
    for chord, command in config.get("account_picker_shortcuts", {}).items():
        row("account_picker_shortcut", [chord], fill(HELP_ROWS["account_picker_shortcut"], command = command))
    tabs = [window_keys.get("tab_" + str(n), [None])[0] for n in range(1, 11)]
    tabs = [c for c in tabs if c]
    if len(tabs) > 2:
        row("tab_select", tabs, fill(HELP_ROWS["tab_select"], count = len(tabs)),
            [chord_label(tabs[0], names, pc) + " … " + chord_label(tabs[-1], names, pc)])
    else:
        row("tab_select", tabs, HELP_ROWS["tab_select_few"])
    step = _by_value(config.get("tab_navigation", TAB_NAVIGATION))
    row("tab_step", step.get("-1", []) + step.get("1", []))
    row("session_new", window_keys.get("new_session", []))
    row("session_step", window_keys.get("previous_session", []) + window_keys.get("next_session", []))
    row("terminal_open", window_keys.get("open_terminal", []))
    row("tab_close", window_keys.get("close_tab", []))
    row("terminal_reopen", window_keys.get("reopen_terminal", []))
    row("session_archive", window_keys.get("close_tab", []))
    row("session_load", window_keys.get("archived_sessions", []))
    move = _by_value(config.get("tab_reorder", TAB_REORDER))
    row("tab_move", move.get("-1", []) + move.get("1", []))
    row("dashboard_reload", config.get("reload_dashboard_keys", RELOAD_DASHBOARD_KEYS))
    for plugin in config.get("tab_types", []):
        for key in ["open", "close", "invoke"]:
            if plugin.get(key):
                row("tab_type", [plugin[key]], fill(HELP_ROWS["tab_type_" + key], title = plugin.get("title", plugin["id"])))
    scroll = _by_value(config.get("transcript_scroll_keys", TRANSCRIPT_SCROLL_KEYS))
    row("scroll_page", scroll.get("page_up", []) + scroll.get("page_down", []))
    row("scroll_top", scroll.get("top", []))
    row("scroll_bottom", scroll.get("bottom", []))
    row("hide_mode", config.get("hide_mode_keys", HIDE_MODE_KEYS))
    row("quote_click", [], keys = [DOUBLE_CLICK])
    selection = _by_value(config.get("output_selection_keys", OUTPUT_SELECTION_KEYS))
    row("select_message", selection.get("previous", []) + selection.get("next", []))
    row("quote_selected", selection.get("quote", []) + selection.get("dismiss", []))
    row("copy_message", config.get("copy_message_keys", COPY_MESSAGE_KEYS))
    find = _by_value(config.get("find_keys", FIND_KEYS))
    row("find_open", find.get("open", []))
    row("find_next", find.get("next", []))
    row("find_previous", find.get("previous", []))
    bar = _by_value(config.get("find_bar_keys", FIND_BAR_KEYS))
    row("find_bar_step", bar.get("next", []) + bar.get("previous", []))
    row("find_bar_close", bar.get("close", []))
    row("newline", ["Shift+Enter"])
    if config.get("ui_flags", {}).get("prompt_history", True):
        row("prompt_history", [own.get("history_previous", "ArrowUp"), own.get("history_next", "ArrowDown")])
    row("clear_draft", config.get("clear_draft_keys", CLEAR_DRAFT_KEYS))
    edge = _by_value(config.get("prompt_selection_shortcuts", PROMPT_SELECTION_SHORTCUTS))
    row("select_edge", edge.get("start", []) + edge.get("end", []))
    word = ("Super" if mac_mode(config) else "Control") if pc else "Alt"
    row("word_move", [word + "+ArrowLeft", word + "+ArrowRight"])
    row("word_delete", [word + "+Backspace", word + "+Delete"])
    row("line_move", ["ArrowUp", "ArrowDown"])
    row("clipboard", [own.get("copy", "Command+C"), own.get("cut", "Command+X"), own.get("paste", "Command+V")])
    row("remove_attachment", [own.get("remove_attachment", "Backspace")])
    zoom_in = window_keys.get("zoom_in", [])
    row("zoom_in", zoom_in, keys = [chord_label(zoom_in[0], names, pc)] if zoom_in else None)
    row("zoom_out", window_keys.get("zoom_out", []))
    if not pc:
        row("hide_app", ["Command+Q"])
    return rows

def help_sheet(config, platform = "macos", version = ""):
    help = help_config(config, platform)
    names = help["key_names"]
    pc = help["pc"]
    hidden = config.get("help", {}).get("unlisted", _HELP_UNLISTED)
    rows = command_help_rows(config) + _help_key_rows(config, names, pc, platform)
    unlisted = []
    for row in rows:
        if row["id"] in hidden:
            unlisted.extend(row["chords"])
    rows = [row for row in rows if row["id"] not in hidden]
    for n, row in enumerate(rows):
        row["n"] = n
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
    own = config.get("ui_keys", {})
    send = own.get("queue", "Command+Enter") if config.get("hold_on_enter", False) else own.get("submit", "Enter")
    if config.get("hold_on_enter", False):
        keys = fill(HELP_INTRO_HOLD, submit = chord_label(own.get("submit", "Enter"), names, pc), send = chord_label(send, names, pc))
    else:
        keys = fill(HELP_INTRO_SEND, send = chord_label(send, names, pc))
    intro = help["intro"] or fill(HELP_INTRO, keys = keys)
    out = []
    for section in sections:
        groups = []
        for group in section["groups"]:
            groups.append({"title": group["title"],
                           "rows": [{"id": r["id"], "keys": r["keys"], "chords": r["chords"], "text": r["text"]}
                                    for r in group["rows"]]})
        out.append({"id": section["id"], "title": section["title"], "groups": groups})
    dismiss = own.get("dismiss", "Escape")
    return {
        "title": fill(help["version_format"], version = version) if version and help["version_format"] else help["title"],
        "banner": bool(help["banner"]),
        "dim": help["dim"],
        "intro": intro,
        "version": "",
        "close": {"keys": [chord_label(dismiss, names, pc)], "text": help["close_text"]},
        "sections": out,
        "ungrouped": ungrouped,
        "unlisted": unlisted,
        "layout": help["layout"],
        "colors": help["colors"],
    }
