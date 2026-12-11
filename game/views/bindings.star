"""Game Layer S3 (t-v2-one-bindings): Every key through one canonical bindings table (menu, help scroll, confirm, disconnected)."""

# Canonical key-binding groups dispatched by the single shortcut path and listed by /help.
# Each entry maps normalized chord -> {"action": str, "desc": str, "listed": bool}.
BINDING_GROUP_ORDER = [
    "ui_keys",
    "session_menu_keys",
    "help_scroll_keys",
    "confirm_keys",
    "disconnected_keys",
    "model_effort_keys",
    "hide_mode_keys",
]

DEFAULT_BINDING_GROUPS = {
    "ui_keys": [
        {"key": "Command+K", "action": "quick_switcher", "desc": "Quick switcher", "listed": True},
        {"key": "Command+Shift+T", "action": "undo_close_tab", "desc": "Undo close tab", "listed": True},
        {"key": "Command+T", "action": "new_terminal", "desc": "New terminal", "listed": True},
        {"key": "Command+W", "action": "close_tab", "desc": "Close tab", "listed": True},
        {"key": "Command+F", "action": "find", "desc": "Find in view", "listed": True},
        {"key": "Escape", "action": "dismiss_modal", "desc": "Dismiss modal", "listed": True, "locked": True},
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
    "cmd": "Command",
    "command": "Command",
    "meta": "Command",
    "ctrl": "Ctrl",
    "control": "Ctrl",
    "alt": "Alt",
    "option": "Alt",
    "shift": "Shift",
}

_MODIFIER_ORDER = ["Command", "Ctrl", "Alt", "Shift"]

# Locked groups cannot be overridden by config.json (ui-spec/01-customizing.md:246,303).
LOCKED_BINDING_GROUPS = ["hide_mode_keys", "model_effort_keys"]

def normalize_key(chord, mac_mode = True):
    """Normalize a key chord string into canonical modifier+key form with stable modifier order."""
    raw = chord.strip()
    if not raw:
        return ""
    parts = [p.strip() for p in raw.split("+") if p.strip()]
    mods_seen = {}
    keys = []
    for p in parts:
        low = p.lower()
        mapped = _KEY_ALIASES.get(low, p.upper() if len(p) == 1 else p)
        if not mac_mode and mapped == "Command":
            mapped = "Ctrl"
        if mapped in _MODIFIER_ORDER:
            mods_seen[mapped] = True
        else:
            keys.append(mapped)
    ordered = [m for m in _MODIFIER_ORDER if m in mods_seen]
    for k in keys:
        ordered.append(k)
    return "+".join(ordered)

def _effective_group(group, config_overrides = {}):
    base = DEFAULT_BINDING_GROUPS.get(group, [])
    if group in LOCKED_BINDING_GROUPS:
        return base
    if config_overrides and group in config_overrides:
        # Preserve any locked entries (e.g. ui_keys.dismiss) from the base table.
        locked_actions = {}
        merged = []
        for entry in base:
            if entry.get("locked", False):
                locked_actions[entry["action"]] = True
                merged.append(entry)
        for entry in config_overrides[group]:
            if entry.get("action", "") not in locked_actions:
                merged.append(entry)
        return merged
    return base

def resolve_binding(group, chord, mac_mode = True, config_overrides = {}, repeat = False):
    """Dispatch a key through the single canonical binding group table."""
    target = normalize_key(chord, mac_mode)
    if not target:
        return {"handled": False, "group": group, "key": "", "action": ""}
    entries = _effective_group(group, config_overrides)
    for entry in entries:
        if normalize_key(entry["key"], mac_mode) == target:
            action = entry["action"]
            # Confirm and disconnect actions ignore key-repeat so holding Enter/Y cannot double-fire.
            if repeat and (group == "confirm_keys" or group == "disconnected_keys"):
                return {"handled": True, "group": group, "key": target, "action": "noop_repeat"}
            return {"handled": True, "group": group, "key": target, "action": action}
    return {"handled": False, "group": group, "key": target, "action": ""}

def list_binding_help_rows(group = "", mac_mode = True, config_overrides = {}):
    """Return ordered /help rows directly from the canonical bindings table."""
    groups = [group] if group else BINDING_GROUP_ORDER
    rows = []
    for g in groups:
        for entry in _effective_group(g, config_overrides):
            if not entry.get("listed", True):
                continue
            rows.append({
                "group": g,
                "key": normalize_key(entry["key"], mac_mode),
                "action": entry["action"],
                "desc": entry.get("desc", ""),
            })
    return rows

def test_bindings_table():
    if normalize_key("Shift+Ctrl+h") != "Ctrl+Shift+H":
        fail("modifier order must normalize to Ctrl+Shift+H")
    if normalize_key("alt+cmd+shift+k", True) != "Command+Alt+Shift+K":
        fail("modifier order must normalize to Command+Alt+Shift+K")
    locked_override = {"hide_mode_keys": [{"key": "X", "action": "hijack", "desc": "bad", "listed": True}]}
    if resolve_binding("hide_mode_keys", "X", True, locked_override)["handled"]:
        fail("hide_mode_keys must stay locked against overrides")
    if resolve_binding("hide_mode_keys", "Command+H", True, locked_override)["action"] != "view.toggle_hide":
        fail("hide_mode_keys default Command+H must remain active")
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
