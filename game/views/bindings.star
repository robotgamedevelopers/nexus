"""Game Layer S3 (t-v2-one-bindings): Canonical key-binding table and single chord normaliser."""

# Canonical key-binding groups aligned with policy/rules/client/window.star (_WINDOW_KEYS) and
# policy/rules/config.json (ui_keys, model_effort_keys, hide_mode_keys), plus modal groups.
BINDING_GROUP_ORDER = [
    "window_keys",
    "ui_keys",
    "session_menu_keys",
    "help_scroll_keys",
    "confirm_keys",
    "disconnected_keys",
    "model_effort_keys",
    "hide_mode_keys",
]

DEFAULT_BINDING_GROUPS = {
    # Matches policy/rules/client/window.star::_WINDOW_KEYS (lines 654-661).
    "window_keys": [
        {"key": "Command+1", "action": "tab_1", "desc": "Switch to tab 1", "listed": True},
        {"key": "Command+2", "action": "tab_2", "desc": "Switch to tab 2", "listed": False},
        {"key": "Command+3", "action": "tab_3", "desc": "Switch to tab 3", "listed": False},
        {"key": "Command+4", "action": "tab_4", "desc": "Switch to tab 4", "listed": False},
        {"key": "Command+5", "action": "tab_5", "desc": "Switch to tab 5", "listed": False},
        {"key": "Command+6", "action": "tab_6", "desc": "Switch to tab 6", "listed": False},
        {"key": "Command+7", "action": "tab_7", "desc": "Switch to tab 7", "listed": False},
        {"key": "Command+8", "action": "tab_8", "desc": "Switch to tab 8", "listed": False},
        {"key": "Command+9", "action": "tab_9", "desc": "Switch to tab 9", "listed": False},
        {"key": "Command+0", "action": "tab_10", "desc": "Switch to tab 10", "listed": False},
        {"key": "Command+=", "action": "zoom_in", "desc": "Zoom in", "listed": True},
        {"key": "Command+Shift++", "action": "zoom_in", "desc": "Zoom in", "listed": False},
        {"key": "Command+-", "action": "zoom_out", "desc": "Zoom out", "listed": True},
        {"key": "Command+K", "action": "quick_switcher", "desc": "Quick switcher", "listed": True},
        {"key": "Command+F", "action": "find", "desc": "Find in view", "listed": True},
        {"key": "Command+Shift+T", "action": "undo_close_tab", "desc": "Undo close tab", "listed": True},
        {"key": "Command+T", "action": "open_terminal", "desc": "New terminal", "listed": True},
        {"key": "Command+W", "action": "close_tab", "desc": "Close tab", "listed": True},
        {"key": "Command+Escape", "action": "stop", "desc": "Stop AI", "listed": True, "locked": True},
    ],
    "ui_keys": [
        {"key": "Enter", "action": "submit", "desc": "Submit prompt", "listed": True, "locked": True},
        {"key": "Command+Enter", "action": "queue", "desc": "Queue prompt", "listed": True, "locked": True},
        {"key": "Command+Shift+Enter", "action": "force_send", "desc": "Force send", "listed": True},
        {"key": "Command+V", "action": "paste", "desc": "Paste", "listed": True},
        {"key": "Command+C", "action": "copy", "desc": "Copy", "listed": True},
        {"key": "Command+X", "action": "cut", "desc": "Cut", "listed": True},
        {"key": "Backspace", "action": "remove_attachment", "desc": "Remove attachment", "listed": False},
        {"key": "Enter", "action": "confirm", "desc": "Confirm", "listed": True},
        {"key": "Escape", "action": "dismiss", "desc": "Dismiss modal", "listed": True, "locked": True},
        {"key": "ArrowUp", "action": "previous", "desc": "Previous item", "listed": False},
        {"key": "ArrowDown", "action": "next", "desc": "Next item", "listed": False},
    ],
    "session_menu_keys": [
        {"key": "ArrowUp", "action": "menu.prev", "desc": "Previous item", "listed": True},
        {"key": "ArrowDown", "action": "menu.next", "desc": "Next item", "listed": True},
        {"key": "Enter", "action": "menu.select", "desc": "Choose item", "listed": True},
        {"key": "Escape", "action": "menu.close", "desc": "Close menu", "listed": True},
    ],
    "help_scroll_keys": [
        {"key": "ArrowUp", "action": "help.scroll_up", "desc": "Scroll help up", "listed": True},
        {"key": "ArrowDown", "action": "help.scroll_down", "desc": "Scroll help down", "listed": True},
        {"key": "PageUp", "action": "help.page_up", "desc": "Page help up", "listed": True},
        {"key": "PageDown", "action": "help.page_down", "desc": "Page help down", "listed": True},
        {"key": "Home", "action": "help.top", "desc": "Jump to top", "listed": False},
        {"key": "End", "action": "help.bottom", "desc": "Jump to bottom", "listed": False},
        {"key": "Escape", "action": "help.close", "desc": "Close help", "listed": True},
    ],
    "confirm_keys": [
        {"key": "Enter", "action": "confirm.accept", "desc": "Confirm action", "listed": True},
        {"key": "Y", "action": "confirm.accept", "desc": "Confirm action", "listed": True},
        {"key": "N", "action": "confirm.cancel", "desc": "Cancel action", "listed": True},
        {"key": "Escape", "action": "confirm.cancel", "desc": "Cancel action", "listed": True},
    ],
    "disconnected_keys": [
        {"key": "Enter", "action": "link.reconnect", "desc": "Reconnect now", "listed": True},
        {"key": "R", "action": "link.reconnect", "desc": "Reconnect now", "listed": True},
        {"key": "Escape", "action": "link.dismiss", "desc": "Dismiss notice", "listed": False},
    ],
    "model_effort_keys": [
        {"key": "Command+M", "action": "picker.model", "desc": "Switch model", "listed": True},
        {"key": "Command+E", "action": "picker.effort", "desc": "Set effort", "listed": True},
    ],
    "hide_mode_keys": [
        {"key": "Command+H", "action": "view.toggle_hide", "desc": "Toggle hide mode", "listed": True},
    ],
}

_KEY_ALIASES = {
    "up": "ArrowUp",
    "arrowup": "ArrowUp",
    "down": "ArrowDown",
    "arrowdown": "ArrowDown",
    "left": "ArrowLeft",
    "arrowleft": "ArrowLeft",
    "right": "ArrowRight",
    "arrowright": "ArrowRight",
    "return": "Enter",
    "enter": "Enter",
    "esc": "Escape",
    "escape": "Escape",
    "pgup": "PageUp",
    "pageup": "PageUp",
    "pgdn": "PageDown",
    "pagedown": "PageDown",
    "home": "Home",
    "end": "End",
    "backquote": "Backquote",
    "`": "Backquote",
    "cmd": "Command",
    "command": "Command",
    "meta": "Command",
    "ctrl": "Ctrl",
    "control": "Ctrl",
    "alt": "Alt",
    "option": "Option",
    "super": "Super",
    "shift": "Shift",
}

_MODIFIER_ORDER = ["Command", "Ctrl", "Option", "Shift"]

# Locked groups cannot be overridden by config.json (ui-spec/01-customizing.md:246,303).
LOCKED_BINDING_GROUPS = ["hide_mode_keys", "model_effort_keys"]

def _split_chord(raw):
    if raw == "+":
        return ["+"]
    if raw.endswith("++"):
        prefix = raw[:-2]
        parts = [p.strip() for p in prefix.split("+") if p.strip()]
        parts.append("+")
        return parts
    return [p.strip() for p in raw.split("+") if p.strip()]

def normalize_key(chord, mac_mode = True):
    """Single canonical chord normaliser used by bindings.star and workspace.star.

    Preserves '+' as a key (e.g. 'Command+Shift++'), normalises modifier order,
    maps PC Alt->Command / Super->Option in mac_mode, and maps Command/Alt->Ctrl off-Mac
    to match C++ KeyBindingTable.
    """
    if type(chord) != "string":
        return ""
    raw = chord.strip()
    if not raw:
        return ""
    parts = _split_chord(raw)
    if not parts:
        return ""
    mods_seen = {}
    keys = []
    n = len(parts)
    for idx in range(n):
        p = parts[idx]
        low = p.lower()
        is_last = (idx == n - 1)
        mapped = _KEY_ALIASES.get(low, p.upper() if len(p) == 1 else p)
        if not is_last:
            if mac_mode:
                if mapped == "Alt":
                    mapped = "Command"
                elif mapped == "Super":
                    mapped = "Option"
            else:
                if mapped == "Command" or mapped == "Alt" or mapped == "Super" or mapped == "Option":
                    mapped = "Ctrl"
            if mapped in _MODIFIER_ORDER:
                mods_seen[mapped] = True
            else:
                keys.append(mapped)
        else:
            keys.append(mapped)
    ordered = [m for m in _MODIFIER_ORDER if m in mods_seen]
    for k in keys:
        ordered.append(k)
    return "+".join(ordered)

def _locked_chords(mac_mode):
    # Only true global locks: hide_mode_keys (Command+H), model_effort_keys (Command+M/E),
    # Escape (ui_keys.dismiss), and Command+Escape (window_keys.stop).
    # Do NOT globally lock Enter / Command+Enter so unrelated modal groups remain usable.
    locked = {}
    for g in LOCKED_BINDING_GROUPS:
        for entry in DEFAULT_BINDING_GROUPS.get(g, []):
            locked[normalize_key(entry["key"], mac_mode)] = True
    locked[normalize_key("Escape", mac_mode)] = True
    locked[normalize_key("Command+Escape", mac_mode)] = True
    return locked

def _coerce_override_entries(group, raw_override):
    if type(raw_override) == "list":
        return raw_override
    if type(raw_override) == "dict":
        out = []
        if group == "ui_keys":
            for act, chord in raw_override.items():
                out.append({"key": str(chord), "action": str(act), "desc": str(act), "listed": True})
        else:
            for chord, act in raw_override.items():
                out.append({"key": str(chord), "action": str(act), "desc": str(act), "listed": True})
        return out
    return []

def _effective_group(group, config_overrides = {}, mac_mode = True):
    base = DEFAULT_BINDING_GROUPS.get(group, [])
    if group in LOCKED_BINDING_GROUPS:
        return base
    if config_overrides and group in config_overrides:
        override_entries = _coerce_override_entries(group, config_overrides[group])
        locked_actions = {}
        merged = []
        for entry in base:
            if entry.get("locked", False):
                locked_actions[entry["action"]] = True
                merged.append(entry)
        locked_keys = _locked_chords(mac_mode)
        for entry in override_entries:
            act = entry.get("action", "")
            if act in locked_actions:
                continue
            norm = normalize_key(entry.get("key", ""), mac_mode)
            if not norm or norm in locked_keys:
                # Refuse rebinding any unlocked entry onto a locked key (Command+H, Command+M/E, Escape, Command+Escape).
                continue
            merged.append(entry)
        return merged
    return base

def resolve_binding(group, chord, mac_mode = True, config_overrides = {}, repeat = False):
    """Dispatch a key through the single canonical binding group table."""
    target = normalize_key(chord, mac_mode)
    if not target:
        return {"handled": False, "group": group, "key": "", "action": ""}
    entries = _effective_group(group, config_overrides, mac_mode)
    for entry in entries:
        if normalize_key(entry["key"], mac_mode) == target:
            action = entry["action"]
            if repeat and (group == "confirm_keys" or group == "disconnected_keys"):
                return {"handled": True, "group": group, "key": target, "action": "noop_repeat"}
            return {"handled": True, "group": group, "key": target, "action": action}
    return {"handled": False, "group": group, "key": target, "action": ""}

def list_binding_help_rows(group = "", mac_mode = True, config_overrides = {}):
    """Return ordered /help rows directly from the canonical bindings table."""
    groups = [group] if group else BINDING_GROUP_ORDER
    rows = []
    for g in groups:
        for entry in _effective_group(g, config_overrides, mac_mode):
            if not entry.get("listed", True):
                continue
            rows.append({
                "group": g,
                "key": normalize_key(entry["key"], mac_mode),
                "action": entry["action"],
                "desc": entry.get("desc", ""),
            })
    return rows

def export_config_json(config_overrides = {}):
    """Export canonical window_keys and ui_keys maps for production C++ WindowShell startup."""
    win_map = {}
    for entry in _effective_group("window_keys", config_overrides, True):
        win_map[entry["key"]] = entry["action"]
    ui_map = {}
    for entry in _effective_group("ui_keys", config_overrides, True):
        ui_map[entry["action"]] = entry["key"]
    return {"window_keys": win_map, "ui_keys": ui_map}

def test_bindings_table():
    if normalize_key("Shift+Ctrl+h") != "Ctrl+Shift+H":
        fail("modifier order must normalize to Ctrl+Shift+H")
    if normalize_key("Command+Shift++", True) != "Command+Shift++":
        fail("trailing '+' key must be preserved in Command+Shift++")
    if normalize_key("Alt+M", True) != "Command+M":
        fail("PC Alt+M in mac_mode must normalize to Command+M")
    if normalize_key("option+cmd+shift+k", True) != "Command+Option+Shift+K":
        fail("modifier order must normalize to Command+Option+Shift+K")
    locked_override = {"hide_mode_keys": [{"key": "X", "action": "hijack", "desc": "bad", "listed": True}]}
    if resolve_binding("hide_mode_keys", "X", True, locked_override)["handled"]:
        fail("hide_mode_keys must stay locked against overrides")
    if resolve_binding("hide_mode_keys", "Command+H", True, locked_override)["action"] != "view.toggle_hide":
        fail("hide_mode_keys default Command+H must remain active")
    # Rebinding onto locked Command+H, Escape, or Command+Escape (stop) must be refused; Enter in confirm_keys remains allowed.
    hijack_cfg = {"window_keys": {"Command+H": "open_terminal", "Escape": "find", "Command+Escape": "find", "Command+J": "open_terminal"}}
    if resolve_binding("window_keys", "Command+H", True, hijack_cfg)["handled"]:
        fail("window_keys override onto locked Command+H must be refused")
    if resolve_binding("window_keys", "Escape", True, hijack_cfg)["handled"]:
        fail("window_keys override onto locked Escape must be refused")
    if resolve_binding("window_keys", "Command+Escape", True, hijack_cfg)["action"] != "stop":
        fail("locked Command+Escape stop must remain active and cannot be taken over by find")
    if resolve_binding("window_keys", "Command+J", True, hijack_cfg)["action"] != "open_terminal":
        fail("valid window_keys config.json map override must work")
    # Enter is NOT globally locked across unrelated groups (confirm_keys override with Enter works).
    custom_confirm = {"confirm_keys": [{"key": "Enter", "action": "confirm.accept", "desc": "ok", "listed": True}]}
    if resolve_binding("confirm_keys", "Enter", True, custom_confirm)["action"] != "confirm.accept":
        fail("Enter must not be globally locked outside ui_keys")
    if resolve_binding("model_effort_keys", "Alt+M", True)["action"] != "picker.model":
        fail("PC Alt+M in mac_mode must hit picker.model")
    r_up = resolve_binding("session_menu_keys", "Up")
    if not r_up["handled"] or r_up["action"] != "menu.prev":
        fail("expected session_menu_keys Up -> menu.prev")
    r_esc = resolve_binding("help_scroll_keys", "Esc")
    if not r_esc["handled"] or r_esc["action"] != "help.close":
        fail("expected help_scroll_keys Esc -> help.close")
    r_y = resolve_binding("confirm_keys", "y")
    if not r_y["handled"] or r_y["action"] != "confirm.accept":
        fail("expected confirm_keys y -> confirm.accept")
    r_rep = resolve_binding("confirm_keys", "Enter", True, {}, True)
    if r_rep["action"] != "noop_repeat":
        fail("expected confirm_keys repeat -> noop_repeat")
    r_win = resolve_binding("hide_mode_keys", "Ctrl+h", False)
    if not r_win["handled"] or r_win["action"] != "view.toggle_hide":
        fail("expected non-mac Ctrl+h -> view.toggle_hide")
    rows = list_binding_help_rows("confirm_keys")
    if len(rows) != 4:
        fail("expected 4 listed confirm_keys help rows")
