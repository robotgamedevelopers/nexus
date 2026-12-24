"""Game Layer S3: Design Tokens, Dark/High-Contrast Palettes, and nexus_ui Live Overlay Validator."""

__exports__ = ("resolve_theme",)

FIXED_CHROME = {
    "tab_style": {
        "fill": "#000000",
        "height": 52,
        "tab_height": 42,
        "ink": "#999999",
        "opacity": 1.0,
        "reserve_width": True,
        "selected_fill": "#86c5ff",
        "selected_ink": "#ffffff",
        "selected_opacity": 0.5,
        "selected_radius": 8,
        "selected_weight": 700,
        "weight": 400,
        "gap": 8,
        "leading": 22.4,
        "divider": "#686868",
    },
    "strip_border_height": 1,
    "tab_divider_height": 2,
    "overlay_opacity": 1,
    "overlay_hotkey": {"code": "Backquote", "modifiers": "Command"},
    "scanner_share_percent": 66.666667,
    "knight_rider_max_width_fraction": 2.0 / 3.0,
    "hide_mode": {"enabled": True, "kinds": ["tool", "bus"], "notice_fragments": [], "peer_talk": "show"},
}

SPACING = {
    "xs": 4,
    "sm": 8,
    "md": 14,
    "lg": 22.4,
    "xl": 28,
    "tablet_edge": 20,
    "column_inset": 16.8,
}

RADII = {
    "pip": 3.36,
    "code": 7,
    "tab": 8,
    "card": 12,
    "modal": 20,
}

TYPOGRAPHY = {
    "body_size": 28,
    "label_size": 24,
    "meta_size": 21,
    "terminal_size": 21,
    "line_pitch": 39.76,
    "entry_gap": 44.8,
    "zoom_step": 0.1,
    "zoom_min": 0.5,
    "zoom_max": 2.0,
}

PALETTES = {
    "dark": {
        "bg0": "#0c0f13",
        "bg1": "#000000",
        "bg2": "#303030",
        "bg3": "#1b1f26",
        "bg4": "#282a2e",
        "bgViewport": "#0c0f13",
        "line1": "#282a2e",
        "line2": "#373737",
        "line3": "#686868",
        "text1": "#f3f3f3",
        "text2": "#e0e4ea",
        "text3": "#9e9e9e",
        "text4": "#8c8c8c",
        "textInverse": "#0c0f13",
        "textSelection": "#264f78",
        "accent": "#86c5ff",
        "accentWeak": "#1f3a52",
        "accentText": "#0c0f13",
        "accentHover": "#9dd0ff",
        "accentPress": "#6eb6f8",
        "success": "#4ade80",
        "warning": "#f59e0b",
        "danger": "#ea3d38",
        "creditsFill": "#831a18",
        "creditsOutline": "#ea3d38",
        "switchFill": "#1479b0",
        "hudFill": "#1b1f26",
        "hudBorder": "#373737",
        "axisX": "#f3f3f3",
        "axisY": "#86c5ff",
        "axisZ": "#9e9e9e",
        "axisW": "#86c5ff",
        "cursorPulseDim": "oklch(0.66 0.10 235)",
        "cursorPulseBright": "oklch(0.86 0.10 235)",
        "cursorRed": "oklch(0.62 0.21 27)",
        "cursorIdle": "oklch(0.50 0.15 262)",
    },
    "high_contrast": {
        "bg0": "#000000",
        "bg1": "#000000",
        "bg2": "#1c1c1c",
        "bg3": "#262626",
        "bg4": "#383838",
        "bgViewport": "#000000",
        "line1": "#707070",
        "line2": "#a0a0a0",
        "line3": "#d4d4d4",
        "text1": "#ffffff",
        "text2": "#ffffff",
        "text3": "#e5e5e5",
        "text4": "#cccccc",
        "textInverse": "#000000",
        "textSelection": "#1d5fa7",
        "accent": "#7cc4ff",
        "accentWeak": "#15406b",
        "accentText": "#000000",
        "accentHover": "#a8d8ff",
        "accentPress": "#58b0ff",
        "success": "#5cf294",
        "warning": "#ffbe3b",
        "danger": "#ff6b66",
        "creditsFill": "#a81c19",
        "creditsOutline": "#ff6b66",
        "switchFill": "#168fd1",
        "hudFill": "#0d0d0d",
        "hudBorder": "#a0a0a0",
        "axisX": "#ffffff",
        "axisY": "#7cc4ff",
        "axisZ": "#e5e5e5",
        "axisW": "#a8d8ff",
        "cursorPulseDim": "oklch(0.72 0.12 235)",
        "cursorPulseBright": "oklch(0.92 0.12 235)",
        "cursorRed": "oklch(0.68 0.22 27)",
        "cursorIdle": "oklch(0.60 0.15 262)",
    },
}

# Keep the shared rules in v1 order so parent refusals name the same setting.
LOCKED_KEYS = {
    "dashboards": "dashboard scripts and styles belong to the trusted client profile (docs/ui-configuration.md)",
    "overlay_hotkey": "the hotkey is Command-backtick (AGENTS.md, \"Launch and the overlay\")",
    "ui_flags.overlay_accessory": "nexus runs as an Accessory app with no Dock icon (AGENTS.md, \"Launch and the overlay\")",
    "ui_keys.dismiss": "Escape backs out one context and hides the overlay (AGENTS.md, \"Launch and the overlay\")",
    "ui_keys.submit": "Enter holds the message, and an empty Enter releases (AGENTS.md, \"AI tabs\")",
    "ui_keys.queue": "Command-Enter sends the held messages with the draft (AGENTS.md, \"AI tabs\")",
    "hold_on_enter": "Enter holds the message in its AI tab (AGENTS.md, \"AI tabs\")",
    "model_effort_keys": "Command-M and Command-E open the model and effort pickers (AGENTS.md, \"AI tabs\")",
    "hide_mode_keys": "Command-H toggles hide mode (AGENTS.md, \"AI tabs\")",
    "tab_groups": "the strip holds the sprint tab, then the AIs, then the terminals (AGENTS.md, \"Tabs\")",
    "tab_reorder": "Command-Shift-PageUp and PageDown reorder a tab within its group (AGENTS.md, \"Tabs\")",
    "reorder_tabs": "click-drag reorders a tab within its group (AGENTS.md, \"Tabs\")",
    "ui_style.zoom_step": "the text scale moves in steps of 0.1 (AGENTS.md, \"Tabs\")",
    "ui_style.zoom_min": "the text scale goes from 0.5 upward (AGENTS.md, \"Tabs\")",
    "ui_scroll": "scrolling is like Safari on macOS, with the owner's tuning (AGENTS.md, \"Scrolling\")",
    # Additional v2 rules.
    "rescue_chord": "rescue chord cannot be rebound",
    "ui_keys.rescue": "rescue chord cannot be rebound",
    "window_keys.rescue": "rescue chord cannot be rebound",
    "client_lock": "client_lock cannot be disabled or bypassed",
    "client_lock.enabled": "client_lock cannot be disabled",
    "ui_flags.protect_overlay_focus": "overlay focus protection is locked",
    "ui_flags.show_security_banner": "security banners cannot be hidden",
    "ui_flags.show_permission_banner": "permission banners cannot be hidden",
    "ui_flags.hide_security_banners": "security banners cannot be hidden",
    "ui_style.scanner_share_percent": "R246: knight_rider max width share is locked at 2/3 (66.666667%)",
    "ui_style.knight_rider_max_width_fraction": "R246: knight_rider max_width_fraction is locked at 2/3",
}

ALLOWED_ROOT_KEYS = [
    "theme_mode", "tab_style", "ui_colors", "ui_palette", "ui_style", "ui_flags", "ui_fonts",
    "ui_keys", "window_keys", "tab_labels", "overlay_opacity", "lock_idle_minutes",
    "client_lock", "rescue_chord", "overlay_hotkey", "hold_on_enter", "model_effort_keys",
    "hide_mode_keys", "tab_groups", "tab_reorder", "reorder_tabs", "ui_scroll",
    "transcript_style", "dashboards", "account_auto_label", "account_menu",
    "account_picker_keys", "account_picker_shortcuts", "account_shortcuts",
    "account_switch_keys", "centered_account_menu", "clear_draft_keys", "clock",
    "close_session", "command_help", "copy_message_keys", "find_bar_keys", "find_keys", "help",
    "hide_when_apps_open", "limit_choice_keys", "message_card", "modals",
    "notification_quiet_ais", "output_selection_keys", "phone", "prompt_commands",
    "prompt_selection_shortcuts", "prompt_style", "quote_style", "reload_dashboard_keys",
    "repeating_keys", "session_menu_passes", "show_tabs", "sign_in_on_select", "sounds",
    "tab_navigation", "tab_navigation_wrap", "tab_types", "terminal_undo_close_kept",
    "terminal_undo_close_seconds", "transcript_scroll_keys", "ui_text",
]

# show, unset and undo still read these. Set is refused: the frame does not apply them.
# These are origin/main's client settings this list added. ui_fonts and ui_keys were already
# listed; the frame applies the canvas colour and the selected-tab opacity, and nothing from those two.
# overlay_opacity, ui_flags, ui_style, transcript_style, tab_labels, window_keys,
# lock_idle_minutes and the other tab_style fields can still be set, though v2's frame
# applies none of them. Refusing them would break recorded v1 cases C04, C07 and C12.
# The Prax window (row 4.3) is what makes those settings true.
UNAPPLIED_ROOTS = [
    "account_auto_label", "account_picker_keys", "account_picker_shortcuts",
    "account_shortcuts", "account_switch_keys", "centered_account_menu", "clear_draft_keys",
    "close_session", "command_help", "copy_message_keys", "find_bar_keys", "find_keys", "help",
    "limit_choice_keys", "message_card", "modals",
    "notification_quiet_ais", "output_selection_keys", "phone", "prompt_commands",
    "prompt_selection_shortcuts", "prompt_style", "quote_style", "repeating_keys", "sign_in_on_select",
    "tab_types", "terminal_undo_close_kept",
    "terminal_undo_close_seconds", "transcript_scroll_keys", "ui_fonts", "ui_keys", "ui_text",
]

_HEX_DIGITS = "0123456789abcdefABCDEF"

def is_hex_color(v):
    if type(v) != "string" or not (len(v) == 7 or len(v) == 9) or v[0] != "#":
        return False
    for i in range(1, len(v)):
        if v[i] not in _HEX_DIGITS:
            return False
    return True

def _hex_byte(s, off):
    hi = _HEX_DIGITS.find(s[off].lower())
    lo = _HEX_DIGITS.find(s[off + 1].lower())
    return hi * 16 + lo

def _rel_luminance(hex_color):
    vals = []
    for off in [1, 3, 5]:
        x = float(_hex_byte(hex_color, off)) / 255.0
        lin = (x / 12.92) if x <= 0.04045 else (x * x * (0.28 + 0.72 * x))
        vals.append(lin)
    return 0.2126 * vals[0] + 0.7152 * vals[1] + 0.0722 * vals[2]

def contrast_ratio(c1, c2):
    l1 = _rel_luminance(c1)
    l2 = _rel_luminance(c2)
    hi = l1 if l1 >= l2 else l2
    lo = l2 if l1 >= l2 else l1
    return (hi + 0.05) / (lo + 0.05)

def check_locked(key):
    for lp, why in LOCKED_KEYS.items():
        if key == lp or key.startswith(lp + ".") or lp.startswith(key + "."):
            return {"ok": False, "error": "locked setting '{}': {}".format(key, why)}
    return {"ok": True}

def window_applies(root):
    if type(root) != "string" or root in UNAPPLIED_ROOTS:
        name = root if type(root) == "string" else ""
        return {"applies": False, "error": "v2's window does not apply " + name + " yet."}
    return {"applies": True}

def _is_num(v):
    return type(v) in ["int", "float"]

def _merge_dict(base, overlay):
    out = dict(base)
    for k, v in overlay.items():
        if k in out and type(out[k]) == "dict" and type(v) == "dict":
            out[k] = _merge_dict(out[k], v)
        else:
            out[k] = v
    return out

# The menu that drops from a tab: each number's range and each colour, as v1.0.80 reads them (src/window_app.cpp).
_ACCOUNT_MENU_RANGES = {
    "row_height": (44, 128), "gap": (0, 64), "padding_x": (0, 64), "radius": (0, 64), "max_width_em": (4, 80),
    "tab_move_bias": (0.25, 4), "tab_move_threshold": (4, 128), "dialog_text_em": (4, 80), "hover_opacity": (0, 1),
    "join_radius": (0, 64),
}
_ACCOUNT_MENU_COLORS = ["fill", "ink", "hover_fill", "mark_ink"]

# The window actions that take no argument (src/window_app.cpp plainCommand), and the tab keys: what may pass an open
# session menu.
_WINDOW_ACTIONS = [
    "open_terminal", "reopen_terminal", "close_terminal", "close_tab", "invoke_service", "clear_composer", "stop",
    "copy_message", "hide_mode", "reload_dashboard", "help", "new_session", "archive_session", "archived_sessions",
    "select_tab",
]

def _menu_problem(merged):
    """What is wrong with the layer's account_menu or session_menu_passes; "" for nothing."""
    menu = merged.get("account_menu", {})
    if type(menu) != "dict":
        return "account_menu must be an object"
    for name, (low, high) in _ACCOUNT_MENU_RANGES.items():
        if name in menu and (not _is_num(menu[name]) or menu[name] < low or menu[name] > high):
            return "account_menu.{} must be a number from {} to {}".format(name, low, high)
    for name in _ACCOUNT_MENU_COLORS:
        if name in menu and not (is_hex_color(menu[name]) and len(menu[name]) == 7):
            return "account_menu." + name + " must be a #rrggbb colour"
    if type(menu.get("join", True)) != "bool":
        return "account_menu.join must be true or false"
    if type(menu.get("mark", "")) != "string" or len(menu.get("mark", "")) > 16:
        return "account_menu.mark must be text of at most 16 characters"
    passes = merged.get("session_menu_passes", [])
    if type(passes) != "list" or len(passes) > 32:
        return "session_menu_passes must be a list of at most 32 window actions"
    for i, action in enumerate(passes):
        if action not in _WINDOW_ACTIONS:
            return "session_menu_passes entry {} is not a window action (such as \"new_session\")".format(i)
    return ""

def _validate_merged(merged):
    mode = merged["theme_mode"]
    for key in ["tab_style", "ui_palette", "ui_colors", "transcript_style"]:
        if type(merged[key]) != "dict":
            return {"ok": False, "error": key + " must be an object"}
    ts = merged["tab_style"]
    h = ts.get("height", 52)
    th = ts.get("tab_height", 42)
    if not _is_num(h) or h < 12 or h > 256:
        return {"ok": False, "error": "tab_style.height out of range [12, 256]"}
    if not _is_num(th) or th < 10 or th > 256 or th > h:
        return {"ok": False, "error": "tab_style.tab_height out of range [10, height]"}
    for opk in ["opacity", "selected_opacity"]:
        ov = ts.get(opk, 1.0)
        if not _is_num(ov) or ov < 0 or ov > 1:
            return {"ok": False, "error": "tab_style." + opk + " out of range [0, 1]"}
    oo = merged["overlay_opacity"]
    if not _is_num(oo) or oo < 0 or oo > 1:
        return {"ok": False, "error": "overlay_opacity must be a number from 0 to 1"}
    lock_mins = merged.get("lock_idle_minutes", None)
    if lock_mins != None and (type(lock_mins) != "int" or lock_mins < 1 or lock_mins > 1440):
        return {"ok": False, "error": "lock_idle_minutes must be null or integer [1, 1440]"}
    pal = dict(PALETTES[mode])
    palette_overrides = merged["ui_palette"]
    for pk, pv in palette_overrides.items():
        if pk not in pal or not is_hex_color(pv):
            return {"ok": False, "error": "invalid ui_palette entry: " + str(pk)}
        pal[pk] = pv
    colors = merged["ui_colors"]
    for ck, cv in colors.items():
        if not is_hex_color(cv):
            return {"ok": False, "error": "ui_colors." + ck + " must be hex color"}
    bg = colors["background"]
    fg = colors["control_ink"]
    palette_bg = palette_overrides.get("bg0", bg)
    palette_fg = palette_overrides.get("text1", fg)
    min_ratio = 7.0 if mode == "high_contrast" else 4.5
    if contrast_ratio(fg, bg) < min_ratio or contrast_ratio(palette_fg, palette_bg) < min_ratio:
        return {"ok": False, "error": "contrast ratio below minimum " + str(min_ratio)}
    transcript = merged["transcript_style"]
    if transcript.get("scanner_motion", "ease") not in ["ease", "linear"]:
        return {"ok": False, "error": 'transcript_style.scanner_motion must be "ease" or "linear"'}
    hm = transcript.get("hide_mode", {})
    if type(hm) != "dict":
        return {"ok": False, "error": "transcript_style.hide_mode must be an object"}
    if hm.get("peer_talk", "show") not in ["show", "fold"]:
        return {"ok": False, "error": "transcript_style.hide_mode.peer_talk must be show or fold"}
    kinds = hm.get("kinds", [])
    if type(kinds) != "list":
        return {"ok": False, "error": "transcript_style.hide_mode.kinds must be an array"}
    for k in kinds:
        if k not in ["tool", "bus", "notice"]:
            return {"ok": False, "error": "transcript_style.hide_mode.kinds cannot hide " + str(k)}
    problem = _menu_problem(merged)
    if problem:
        return {"ok": False, "error": problem}
    return {"ok": True, "palette": pal}

# Defaults for the client settings origin/main's table has and this validator did not.
# A person's ui-layer.json names these keys. show, unset and undo read them. Set is refused
# (window_applies): v2's window does not apply the root yet. theme_mode, client_lock and
# rescue_chord are v2 keys and are not in this table.
#
# From origin/main policy/rules/config.json:
#   account_menu, account_picker_shortcuts, account_switch_keys, centered_account_menu (true),
#   clock, close_session, copy_message_keys, find_bar_keys, find_keys, hide_when_apps_open,
#   message_card, notification_quiet_ais, output_selection_keys, prompt_style, quote_style,
#   sign_in_on_select (true), sounds, ui_text.
#
V1_LAYER_DEFAULTS = {
    "account_menu": {
        "dialog_text_em": 16,
        "fill": "#2a2a2a",
        "gap": 4,
        "hover_fill": "#86c5ff",
        "hover_opacity": 0.5,
        "ink": "#ffffff",
        "join": True,
        "join_radius": 10,
        "mark": "✓",
        "mark_ink": "#86c5ff",
        "max_width_em": 22,
        "padding_x": 14,
        "radius": 10,
        "row_height": 44,
        "tab_move_bias": 1,
        "tab_move_threshold": 12,
    },
    "account_picker_shortcuts": {},
    "account_switch_keys": {},
    "centered_account_menu": True,
    "clock": {
        "visible": True,
        "format": "{weekday} {day} {month} {hour12}:{minute} {ampm}",
        "weekdays": ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"],
        "months": ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"],
        "am": "AM",
        "pm": "PM",
    },
    "close_session": {
        "confirm": "/close confirm",
    },
    "copy_message_keys": ["Command+Shift+C"],
    "find_bar_keys": {
        "Enter": "next",
        "Shift+Enter": "previous",
        "Escape": "close",
    },
    "find_keys": {
        "Command+F": "open",
        "Command+G": "next",
        "Command+Shift+G": "previous",
    },
    "hide_when_apps_open": ["com.blacktree.Quicksilver"],
    "message_card": {
        "ask_width_em": 40,
        "backdrop_opacity": 0.5,
        "email_ink": "#477fba",
        "email_weight": 700,
        "fill": "#303030",
        "ink": "#ffffff",
        "radius": 20,
        "selected_opacity": 0.5,
        "selected_radius": 8,
        "selector_width_em": 16,
        "visible_rows": 10,
        "side_extension": 20,
        "text_size": 34,
        "unselected_weight": 400,
        "vertical_extension": 10,
    },
    "notification_quiet_ais": [],
    "output_selection_keys": {
        "Shift+ArrowUp": "previous",
        "Shift+ArrowDown": "next",
        "Escape": "dismiss",
        "Enter": "quote",
    },
    "prompt_style": {
        "bold": False,
        "border": "#3a3a3a",
        "caret_aspect": 0.618034,
        "caret_bottom_hold": 0.1,
        "caret_fall_ratio": 2,
        "caret_gap": 2,
        "caret_height": 28,
        "caret_hold": 0.1,
        "caret_ink": "#ff801f",
        "caret_offset_y": 2,
        "caret_peak": 3,
        "caret_radius": 3.36,
        "caret_seconds": 1.8,
        "fill": "#272728",
        "ink": "#f3f3f3",
        "radius": 20.16,
        "text_peak": 1.8,
        "width": 98,
    },
    "quote_style": {
        "show_marks": False,
        "outline_width": 3,
    },
    "sign_in_on_select": True,
    "sounds": {
        "cancel": {
            "attack_ms": 12,
            "decay_ms": 15,
            "duration_ms": 30,
            "from_hz": 285,
            "gain": 0.05,
            "to_hz": 285,
        },
        "chick": {
            "attack_ms": 0.2,
            "decay_ms": 5,
            "duration_ms": 8,
            "gain": 0.09,
            "noise": True,
        },
        "close": {
            "duration_ms": 165,
            "from_hz": 680,
            "gain": 0.09,
            "to_hz": 245,
        },
        "modal_open": {
            "attack_ms": 1,
            "decay_ms": 45,
            "duration_ms": 50,
            "from_hz": 590,
            "gain": 0.0207,
            "synth": True,
            "to_hz": 590,
        },
        "session_menu_open": {
            "duration_ms": 24,
            "from_hz": 1660,
            "gain": 0.012,
            "to_hz": 1440,
        },
        "session_close": {
            "parts": [
                {
                    "attack_ms": 1,
                    "decay_ms": 45,
                    "duration_ms": 50,
                    "from_hz": 590,
                    "gain": 0.0207,
                    "synth": True,
                    "to_hz": 590,
                },
                {
                    "attack_ms": 3,
                    "decay_ms": 70,
                    "duration_ms": 60,
                    "from_hz": 300,
                    "gain": 0.0292,
                    "to_hz": 270,
                },
            ],
        },
        "confirm": {
            "duration_ms": 80,
            "from_hz": 580,
            "gain": 0.09,
            "to_hz": 920,
        },
        "dialog": {
            "duration_ms": 70,
            "from_hz": 465,
            "gain": 0.07,
            "to_hz": 620,
        },
        "discard": {
            "duration_ms": 24,
            "from_hz": 750,
            "gain": 0.045,
            "to_hz": 250,
        },
        "hold": {
            "gain": 0,
        },
        "nudge": {
            "duration_ms": 220,
            "from_hz": 660,
            "gain": 0.053,
            "notes": 2,
            "synth": False,
            "to_hz": 990,
        },
        "open": {
            "duration_ms": 145,
            "from_hz": 310,
            "gain": 0.11,
            "to_hz": 820,
        },
        "ready": {
            "duration_ms": 320,
            "from_hz": 285,
            "gain": 0.12,
            "to_hz": 1140,
        },
        "send": {
            "duration_ms": 65,
            "from_hz": 520,
            "gain": 0.045,
            "to_hz": 690,
        },
        "session_new": {
            "attack_ms": 6,
            "decay_ms": 90,
            "duration_ms": 60,
            "from_hz": 500,
            "gain": 0.08,
            "to_hz": 650,
        },
        "startup": {
            "duration_ms": 850,
            "from_hz": 185,
            "gain": 0.11,
            "synth": True,
            "to_hz": 555,
        },
        "step": {
            "duration_ms": 24,
            "from_hz": 1660,
            "gain": 0.012,
            "to_hz": 1440,
        },
        "select": {
            "duration_ms": 42,
            "from_hz": 710,
            "gain": 0.07,
            "to_hz": 510,
        },
        "tab": "select",
    },
    "ui_text": {
        "image_clip_text": "[Image: {image}]",
        "image_copy": "Copy Image",
        "image_copy_failed": "Could not copy the image {image}: the system refused the clipboard.",
        "sign_in_action": "Sign in to {account}",
        "sign_in_hint": "Press Enter or click to sign in.",
        "dashboard_unavailable": "this build has no dashboard",
        "dashboard_failed": "Dashboard unavailable",
        "connecting_label": "Connecting to nexus",
        "disconnected_label": "Disconnected",
        "prompt_failure": "Prompt application: {reason}",
        "prompt_limit": "draft exceeds the prompt limit",
        "connect_sign_out": "Connect to the nexus server to log out.",
        "enable_sign_out": "Enable the sign_out operation in the client prompt policy to use /logout.",
        "combined_message_limit": "The combined message exceeds 32 KB. Shorten the current line before adding it.",
        "account_switch_pending": "{ai} has no accounts on this server, or a switch is on its way.",
        "secret_reveal": "Hold to reveal",
        "account_title": "Account",
        "sign_in_title": "Sign in",
        "sign_out_title": "Log out",
        "cancel": "Cancel",
        "logout_failed": "Could not log out. Your account is unchanged.",
        "session_new_prompt": "Let's begin",
        "session_unnamed": "new session",
        "load_title": "Load Session",
        "load_empty": "No archived sessions",
        "no_linked_accounts": "No accounts are linked to this AI.",
        "no_signed_in_account": "{ai} has no signed-in account.",
        "sign_in_another": "Log in to a new account…",
        "hide_mode_item": "Hide mode",
        "model_item": "Model: {model}",
        "model_item_unknown": "Model",
        "effort_item": "Effort: {effort}",
        "effort_item_unknown": "Effort",
        "server_title": "Server",
        "server_description": "Your login and the server's name, as user@host.",
        "server_placeholder": "you@your-mac.your-tailnet.ts.net",
        "service_required": "Connect to a server and configure a service for this tab type.",
        "renderer_unavailable": "The native renderer for this tab is unavailable. Check its registration.",
        "change_server": "Change server",
        "open_ai_account": "Open an AI's tab to choose its account.",
        "connect_choose_account": "Connect to the nexus server to choose an account.",
        "cut_prompt": "{omitted} of {given} bytes were left out: the prompt holds 32 KB.",
        "clipboard_file_failed": "Could not read {file} from the clipboard.",
        "clipboard_failed": "Could not read the clipboard.",
        "clipboard_empty": "No files could be read from the clipboard.",
        "clipboard_size": "Paste individual files up to 32 MiB each.",
        "clipboard_image_failed": "The clipboard image could not be read within the 32 MiB limit.",
        "attachment_more": "+{count}",
        "attachment_failed": "Attachment failed: {reason}",
        "bus_label": "message from {sender}",
        "find_count": "{current} of {total}",
        "find_count_loading": "{current} of {total}, history still loading",
        "find_none": "No matches",
        "find_previous": "↑",
        "find_next": "↓",
        "show_details": "Details",
        "hide_details": "Hide details",
        "notification_question_title": "{ai} has a question",
        "notification_finished_title": "{ai} finished",
        "notification_failed_title": "{ai} needs you",
        "notification_question_body": "{ai} asked you something.",
        "notification_finished_body": "{ai} finished a long turn.",
        "notification_failed_body": "{ai} ran into a problem.",
        "secrets_usage": "Use /secrets, /secrets NAME or /secrets set NAME.",
        "secrets_needs_account": "Select a connected AI account to open its vault.",
        "stop_needs_ai": "Select an AI conversation to stop its current turn.",
        "close_needs_ai": "Select an AI conversation connected to its server to close its session.",
        "restart_unsupported": "/restart is not supported here yet: quit nexus and start it again. The server and the AIs keep running either way.",
        "quit_unsupported": "This window cannot quit itself.",
        "select_usage": "Use {command} followed by one account email.",
        "help_failed": "/help: {reason}",
        "help_missing": "the client policy gives no help sheet",
        "image_more": "[More images not shown: one reply shows at most {count}.]",
        "image_named": "{alt} ({path})",
        "image_no_session": "[Image not shown: {image}: this tab has no session yet.]",
        "image_waiting": "[Image {image}: asking the server for it.]",
        "image_not_shown": "[Image not shown: {image}: {reason}.]",
        "image_undecodable": "it did not decode ({status})",
        "credits_out": "Out of credits",
        "credits_resets_at": "Resets at {weekday} {day} {month}, {hour12}:{minute} {ampm}",
        "lock_title": "nexus is locked",
        "lock_title_prompting": "nexus is waiting for you",
        "lock_prompting": "Confirm it is you with {method}.",
        "lock_again_key": "Press Return or click here to unlock with {method}.",
        "lock_again_tap": "Tap to unlock with {method}.",
        "lock_sleep": "Locked when this computer went to sleep. {again}",
        "lock_screen_lock": "Locked when the screen locked. {again}",
        "lock_session_switch": "Locked when another user session took the screen. {again}",
        "lock_background": "Locked when nexus went to the background. {again}",
        "lock_idle": "Locked after a while without use. {again}",
        "lock_detail": " ({detail})",
        "lock_failed": "Not unlocked: {method} did not confirm you{detail}. {again}",
        "lock_cancelled": "Not unlocked: the prompt was cancelled{detail}. {again}",
        "lock_unavailable": "Not unlocked: {method} is not available{detail}. Set it up in the system's settings, then {retry}",
        "lock_retry_key": "press Return or click here.",
        "lock_retry_tap": "tap here.",
        "lock_method_macos": "Touch ID or your password",
        "lock_method_windows": "Windows Hello",
        "lock_method_linux": "your desktop's own screen lock",
        "lock_method_ios_face_id": "Face ID or your passcode",
        "lock_method_ios_touch_id": "Touch ID or your passcode",
        "lock_method_ios_passcode": "your passcode",
        "sign_in_locked": "Unlock nexus to sign in.",
        "sign_in_other_tab": "Continue this sign-in in the tab that started it.",
        "sign_in_other_window": "This sign-in is open in another nexus window.",
        "sign_in_opening": "Opening the sign-in page…",
        "sign_in_bad_address": "The sign-in address failed validation.",
        "sign_in_server_machine": "Open nexus on the server machine to sign in.",
        "sign_in_callback_gone": "The sign-in callback is no longer waiting. Retry when this attempt ends.",
        "sign_in_code_name": "sign-in code",
        "sign_in_code_hint": "Paste the code here",
        "vault_title": "Secrets",
        "vault_enter_value": "Enter the value, then press Return to save.",
        "vault_save_failed": "Could not save. Press Return to retry.",
        "vault_unavailable": "The vault is unavailable. Close and try again.",
        "vault_failed": "The vault request failed.",
        "vault_empty": "No stored secrets. Use /secrets set NAME to add one.",
    },
}

def _header_problem(layer):
    """Why the header's settings cannot be drawn with, "" when they can (v1.0.80: src/window_app.cpp clock names and
    flags, by its limits: 7 weekdays and 12 months of at most 64 bytes, a clock's text of at most 256)."""
    for name in ["show_tabs", "tab_navigation_wrap"]:
        if type(layer.get(name, True)) != "bool":
            return name + " must be true or false"
    steps = layer.get("tab_navigation", {})
    if type(steps) != "dict" or any([type(by) != "int" for by in steps.values()]):
        return "tab_navigation maps a chord to how many tabs it steps, a whole number"
    keys = layer.get("reload_dashboard_keys", [])
    if type(keys) != "list" or any([type(k) != "string" for k in keys]):
        return "reload_dashboard_keys must be a list of chords"
    style = layer.get("ui_style", {})
    if type(style) == "dict":
        # The text scale's (v1.0.80: src/window_app.cpp, by its limits).
        zoom = {"zoom_step": 0.1, "zoom_min": 0.5, "zoom_max": 2, "default_zoom_desktop": 1, "default_zoom_mobile": 0.8}
        zoom.update({k: v for k, v in style.items() if k in zoom})
        if any([type(v) not in ["int", "float"] for v in zoom.values()]):
            return "ui_style's zoom settings are numbers"
        for name, low, high in [("zoom_step", 0.01, 1), ("zoom_min", 0.1, 1), ("zoom_max", 1, 8),
                                ("default_zoom_desktop", zoom["zoom_min"], zoom["zoom_max"]),
                                ("default_zoom_mobile", zoom["zoom_min"], zoom["zoom_max"])]:
            if zoom[name] < low or zoom[name] > high:
                return "ui_style." + name + " must be from " + str(low) + " to " + str(high)
    clock = layer.get("clock", {})
    if type(clock) != "dict":
        return "clock must be an object"
    for name, value in clock.items():
        if name == "visible":
            if type(value) != "bool":
                return "clock.visible must be true or false"
        elif name in ["weekdays", "months"]:
            count = 7 if name == "weekdays" else 12
            if type(value) != "list" or len(value) != count or any([type(v) != "string" or len(v) > 64 for v in value]):
                return "clock." + name + " must be " + str(count) + " names of at most 64 bytes"
        elif name in ["am", "pm", "format"]:
            if type(value) != "string" or len(value) > (256 if name == "format" else 64):
                return "clock." + name + " must be a text of at most " + ("256" if name == "format" else "64") + " bytes"
        else:
            return "clock." + name + " is no setting the window knows"
    return ""

def resolve_theme(layer = {}, palette_name = "dark"):
    if type(layer) != "dict":
        return {"ok": False, "error": "layer must be a dict"}
    if "dashboards" in layer:
        return {"ok": False, "error": "dashboards is locked to the client profile"}
    problem = _header_problem(layer)
    if problem:
        return {"ok": False, "error": problem}
    eff_mode = layer.get("theme_mode", palette_name)
    if type(eff_mode) != "string" or eff_mode not in PALETTES:
        return {"ok": False, "error": "theme_mode must be dark or high_contrast"}
    pal_def = PALETTES[eff_mode]
    base = _merge_dict({
        "theme_mode": eff_mode,
        "tab_style": dict(FIXED_CHROME["tab_style"]),
        "strip_border_height": FIXED_CHROME["strip_border_height"],
        "tab_divider_height": FIXED_CHROME["tab_divider_height"],
        "overlay_opacity": FIXED_CHROME["overlay_opacity"],
        "overlay_hotkey": dict(FIXED_CHROME["overlay_hotkey"]),
        "scanner_share_percent": FIXED_CHROME["scanner_share_percent"],
        "knight_rider_max_width_fraction": FIXED_CHROME["knight_rider_max_width_fraction"],
        "transcript_style": {"hide_mode": dict(FIXED_CHROME["hide_mode"])},
        "ui_palette": {},
        "ui_colors": {
            "background": pal_def["bg0"],
            "control_ink": pal_def["text1"],
        },
        "spacing": dict(SPACING),
        "radii": dict(RADII),
        "typography": dict(TYPOGRAPHY),
    }, V1_LAYER_DEFAULTS)
    merged = _merge_dict(base, layer)
    v = _validate_merged(merged)
    if not v["ok"]:
        return v
    merged["palette"] = v["palette"]
    return {"ok": True, "theme": merged}

def _split_key(key):
    if type(key) != "string" or not key:
        return {"ok": False, "error": "key must be a non-empty string"}
    parts = key.split(".")
    if len(parts) > 8:
        return {"ok": False, "error": "key depth > 8"}
    for p in parts:
        if not p:
            return {"ok": False, "error": "empty path component in " + key}
    if parts[0] not in ALLOWED_ROOT_KEYS:
        return {"ok": False, "error": "unknown root key: " + parts[0]}
    return {"ok": True, "parts": parts}

def _get_path(obj, parts):
    cur = obj
    for p in parts:
        if type(cur) != "dict" or p not in cur:
            return {"found": False, "value": None}
        cur = cur[p]
    return {"found": True, "value": cur}

def _set_path(obj, parts, val):
    root = dict(obj)
    trail = [root]
    cur = root
    for i in range(len(parts) - 1):
        p = parts[i]
        nxt = dict(cur[p]) if (p in cur and type(cur[p]) == "dict") else {}
        cur[p] = nxt
        trail.append(nxt)
        cur = nxt
    cur[parts[-1]] = val
    for i in range(len(parts) - 2, -1, -1):
        trail[i][parts[i]] = trail[i + 1]
    return trail[0]

def _unset_path(obj, parts):
    if not _get_path(obj, parts)["found"]:
        return dict(obj)
    root = dict(obj)
    trail = [root]
    cur = root
    for i in range(len(parts) - 1):
        nxt = dict(cur[parts[i]])
        cur[parts[i]] = nxt
        trail.append(nxt)
        cur = nxt
    cur.pop(parts[-1])
    for i in range(len(parts) - 2, -1, -1):
        if len(trail[i + 1]) == 0:
            trail[i].pop(parts[i])
        else:
            trail[i][parts[i]] = trail[i + 1]
    return trail[0]

# The window's sounds (scripts/views/window_sounds.star plays them): the shipped cues, each field a layer names changed.
# V1_COPY_CUE is the one cue v1.0.80 ships outside its config.json (src/window_app.h copyChirp).
V1_COPY_CUE = {"from_hz": 1600, "to_hz": 480, "duration_ms": 32, "gain": 0.04}

def merged_sounds(layer):
    shipped = dict(V1_LAYER_DEFAULTS["sounds"], copy = V1_COPY_CUE)
    yours = layer.get("sounds", {}) if type(layer) == "dict" else {}
    return _merge_dict(shipped, yours) if type(yours) == "dict" else shipped

# A part's fields and their ranges (v1.0.80 src/window_app.cpp, `sounds`).
_CUE_NUMBERS = {
    "from_hz": (40, 8000),
    "to_hz": (40, 8000),
    "duration_ms": (5, 1500),
    "gain": (0, 1),
    "notes": (1, 4),
    "attack_ms": (0, 100),
    "decay_ms": (0, 4000),
    "sweep_ms": (0, 1000),
    "gap_ms": (0, 1000),
}
_CUE_FLAGS = ["synth", "noise"]
_CUE_SHAPE = ["attack_ms", "decay_ms", "sweep_ms", "noise"]

def _cue_part(where, given):
    if type(given) != "dict":
        return {"error": where + " must be an object"}
    part = {}
    for field, bounds in _CUE_NUMBERS.items():
        least, most = bounds
        if field in given:
            v = given[field]
            if not _is_num(v) or v < least or v > most:
                return {"error": "{}.{} must be a number from {} to {}".format(where, field, least, most)}
            part[field] = v
    for field in _CUE_FLAGS:
        if field in given:
            if type(given[field]) != "bool":
                return {"error": "{}.{} must be true or false".format(where, field)}
            part[field] = given[field]
    notes = part.get("notes", 1)
    if notes != int(notes):
        return {"error": where + ".notes must be a whole number"}
    if notes != 1 and [f for f in _CUE_SHAPE if part.get(f, 0)]:
        return {"error": where + ".notes must be 1 with attack_ms, decay_ms, sweep_ms or noise"}
    return {"part": part}

def cue_parts(sounds, name):
    """The cue `name` of `sounds`, as v1.0.80 reads one: an object is one part; {"parts": [...]} is two to four, each an
    object or the name of a cue that is one part; a string is another cue's name. {"parts": [...]}, none for a name with
    no entry (silent), or {"error": why}."""
    where = "sounds." + name
    if name not in sounds:
        return {"parts": []}
    given = sounds[name]
    if type(given) == "string":
        if type(sounds.get(given, None)) != "dict":
            return {"error": "{} names {}, which is no cue of its own".format(where, repr(given))}
        given = sounds[given]
    if type(given) != "dict":
        return {"error": where + " must be a cue or the name of one"}
    if "parts" not in given:
        one = _cue_part(where, given)
        return {"parts": [one["part"]]} if "part" in one else one
    rows = given["parts"]
    if type(rows) != "list" or len(rows) < 2 or len(rows) > 4 or len(given) != 1:
        return {"error": where + ".parts must be a list of 2 to 4 parts, with nothing beside it"}
    parts = []
    for i in range(len(rows)):
        row = rows[i]
        at = "{}.parts[{}]".format(where, i)
        if type(row) == "string":
            row = sounds.get(row, None)
            if type(row) != "dict" or "parts" in row:
                return {"error": "{} names {}, which is no cue of one part".format(at, repr(rows[i]))}
        one = _cue_part(at, row)
        if "part" not in one:
            return one
        if one["part"].get("gain", 0) <= 0:
            return {"error": at + ".gain must be above 0"}
        parts.append(one["part"])
    return {"parts": parts}

# The overlay's zoom and fade (scripts/views/window_overlay.star), in v1's ranges (v1.0.80 src/window_app.cpp:1076).
OVERLAY_RANGES = {"overlay_show_seconds": (0, 1), "overlay_hide_seconds": (0, 1), "overlay_scale_from": (0.5, 1)}

def _check_overlay_style(style):
    for name, (least, most) in OVERLAY_RANGES.items():
        v = style.get(name, most) if type(style) == "dict" else most
        if type(v) not in ["int", "float"] or v < least or v > most:
            return {"ok": False, "error": "ui_style.{} must be a number from {} to {}".format(name, least, most)}
    return {"ok": True}

def _check_launchers(apps):
    if type(apps) != "list" or len(apps) > 64 or any([type(a) != "string" or not a or len(a) > 255 for a in apps]):
        return {"ok": False, "error": "hide_when_apps_open must be a list of at most 64 bundle ids"}
    return {"ok": True}

def check_setting(root, layer):
    """Whether `layer`, just given a value under `root`, is one the window can use: {"ok": True}, or the reason."""
    if root == "ui_style":
        return _check_overlay_style(layer.get("ui_style", {}))
    if root == "hide_when_apps_open":
        return _check_launchers(layer.get("hide_when_apps_open", []))
    if root != "sounds":
        return {"ok": True}
    if type(layer.get("sounds", {})) != "dict":
        return {"ok": False, "error": "sounds must be an object"}
    sounds = merged_sounds(layer)
    for name in sounds:
        got = cue_parts(sounds, name)
        if "error" in got:
            return {"ok": False, "error": got["error"]}
    return {"ok": True}

def _still_fits(root, before, after):
    # Taking a value back may not break a layer that fitted; one that did not fit can always be taken back.
    return check_setting(root, after) if check_setting(root, before)["ok"] else {"ok": True}

def apply_layer_op(layer, history, op, key = "", value = None, actor = "ai", reason = "", now_ms = 0):
    hist = list(history)
    if op == "show":
        return {"ok": True, "layer": dict(layer), "history": hist}
    if op == "history":
        return {"ok": True, "layer": dict(layer), "history": hist}
    if op == "undo":
        if not hist:
            return {"ok": False, "error": "ui-layer history is empty"}
        last = hist[-1]
        lk = check_locked(last["key"])
        if not lk["ok"]:
            return lk
        next_layer = _set_path(layer, last["key"].split("."), last["old_value"]) if last["had_old"] else _unset_path(layer, last["key"].split("."))
        fits = _still_fits(last["key"].split(".")[0], layer, next_layer)
        if not fits["ok"]:
            return fits
        return {"ok": True, "layer": next_layer, "history": hist[:-1], "reverted": last}

    sp = _split_key(key)
    if not sp["ok"]:
        return sp
    parts = sp["parts"]
    # The lock first. ui_keys holds a locked field and is also unapplied, so the
    # permanent refusal wins. An unlocked root the window does not apply is refused after.
    lk = check_locked(key)
    if not lk["ok"]:
        return lk
    if op == "set" and parts[0] in UNAPPLIED_ROOTS:
        return {"ok": False, "error": "v2's window does not apply " + parts[0] + " yet."}
    prev = _get_path(layer, parts)
    if op == "set":
        next_layer = _set_path(layer, parts, value)
        rt = resolve_theme(next_layer)
        if not rt["ok"]:
            return rt
        fits = check_setting(parts[0], next_layer)
        if not fits["ok"]:
            return fits
        entry = {"ts_ms": now_ms, "actor": actor, "op": "set", "key": key, "had_old": prev["found"], "old_value": prev["value"], "new_value": value, "reason": reason}
        return {"ok": True, "layer": next_layer, "history": hist + [entry], "theme": rt["theme"]}
    if op == "unset":
        next_layer = _unset_path(layer, parts)
        rt = resolve_theme(next_layer)
        if not rt["ok"]:
            return rt
        fits = _still_fits(parts[0], layer, next_layer)
        if not fits["ok"]:
            return fits
        entry = {"ts_ms": now_ms, "actor": actor, "op": "unset", "key": key, "had_old": prev["found"], "old_value": prev["value"], "new_value": None, "reason": reason}
        return {"ok": True, "layer": next_layer, "history": hist + [entry], "theme": rt["theme"]}
    return {"ok": False, "error": "unknown nexus_ui op: " + str(op)}

def test_menu_settings():
    good = {"account_menu": {"fill": "#104020", "row_height": 60, "join": False, "mark": "*"}, "session_menu_passes": ["help", "select_tab"]}
    if not resolve_theme(good)["ok"]:
        fail("the menu's settings are taken: " + resolve_theme(good)["error"])
    for layer, name in [
        ({"account_menu": 5}, "account_menu"),
        ({"account_menu": {"fill": "blue"}}, "account_menu.fill"),
        ({"account_menu": {"row_height": 43}}, "account_menu.row_height"),
        ({"account_menu": {"tab_move_bias": "2"}}, "account_menu.tab_move_bias"),
        ({"account_menu": {"join": 1}}, "account_menu.join"),
        ({"account_menu": {"mark": "a mark that is too long"}}, "account_menu.mark"),
        ({"session_menu_passes": 5}, "session_menu_passes"),
        ({"session_menu_passes": ["new_session", "fly"]}, "session_menu_passes entry 1"),
    ]:
        got = resolve_theme(layer)
        if got["ok"] or not got["error"].startswith(name + " "):
            fail(name + " is refused by name: " + str(got.get("error")))

def test_theme_tokens_and_locked_refusals():
    rt = resolve_theme()
    if not rt["ok"]:
        fail("default dark theme invalid: " + rt["error"])
    ts = rt["theme"]["tab_style"]
    if ts["height"] != 52 or ts["tab_height"] != 42:
        fail("expected tab_style 52 / 42")
    if rt["theme"]["transcript_style"]["hide_mode"]["peer_talk"] != "show" or rt["theme"]["scanner_share_percent"] != 66.666667:
        fail("expected v1.0.42 peer_talk=show and R246 scanner_share_percent=66.666667")
    hc = resolve_theme({}, "high_contrast")
    if not hc["ok"] or hc["theme"]["palette"]["text1"] != "#ffffff":
        fail("high contrast palette invalid")
    if not resolve_theme({"overlay_opacity": 0})["ok"]:
        fail("zero overlay opacity should be accepted")
    for layer, error in [
        ({"theme_mode": []}, "theme_mode must be dark or high_contrast"),
        ({"tab_style": False}, "tab_style must be an object"),
        ({"ui_colors": None}, "ui_colors must be an object"),
        ({"ui_palette": []}, "ui_palette must be an object"),
        ({"transcript_style": {"hide_mode": 4}}, "transcript_style.hide_mode must be an object"),
        ({"transcript_style": {"hide_mode": {"kinds": "tool"}}}, "transcript_style.hide_mode.kinds must be an array"),
    ]:
        bad = resolve_theme(layer)
        if bad["ok"] or bad["error"] != error:
            fail("expected refusal for " + str(layer))

    # Valid live overlay set -> undo roundtrip
    r1 = apply_layer_op({}, [], "set", "tab_style.selected_opacity", 0.75, "emma", "brighter pill", 100)
    if not r1["ok"] or r1["layer"]["tab_style"]["selected_opacity"] != 0.75:
        fail("valid set should succeed")
    r2 = apply_layer_op(r1["layer"], r1["history"], "undo", "", None, "emma", "revert", 200)
    if not r2["ok"] or len(r2["layer"]) != 0:
        fail("undo should cleanly empty layer")

    # Locked refusals
    locked_cases = [
        ("overlay_hotkey", {"code": "Space", "modifiers": "Command"}),
        ("rescue_chord", "Control+Q"),
        ("client_lock", False),
        ("client_lock.enabled", False),
        ("dashboards.X.script", ""),
        ("lock_idle_minutes", 0),
        ("ui_flags.show_security_banner", False),
        ("ui_flags.show_permission_banner", False),
        ("ui_flags.hide_security_banners", True),
        ("ui_keys.dismiss", "Control+G"),
        ("tab_groups", ["terminals", "ais"]),
        ("tab_style.height", 500),
        ("tab_style.tab_height", 80),
        ("ui_colors.control_ink", "#111418"),
        ("ui_palette.bg0", "#ffffff"),
        ("ui_palette.text1", "#111418"),
        ("ui_palette.text1", "not-hex"),
        ("ui_style.scanner_share_percent", 100),
        ("ui_style.knight_rider_max_width_fraction", 1.0),
    ]
    for k, v in locked_cases:
        bad = apply_layer_op({}, [], "set", k, v, "emma", "bad")
        if bad["ok"]:
            fail("expected refusal for " + k + "=" + str(v))
        if k == "ui_keys.dismiss" and "locked" not in bad.get("error", ""):
            fail("ui_keys.dismiss must be refused as locked: " + bad.get("error", ""))

    refused_sound = apply_layer_op({}, [], "set", "sounds.tab", "ding", "emma", "no")
    if refused_sound["ok"] or refused_sound["error"] != "sounds.tab names \"ding\", which is no cue of its own":
        fail("a cue that names nothing must be refused")
    for key, value in [
        ("sounds.tab.gain", 0.2),
        ("sounds.send", {"from_hz": 40, "to_hz": 8000, "notes": 4, "gain": 1}),
        ("sounds.menu_open", {"parts": ["chick", {"from_hz": 500, "gain": 0.1}]}),
        ("sounds.menu_open", "step"),
        ("sounds.hold.gain", 0.05),
    ]:
        good = apply_layer_op({}, [], "set", key, value, "emma", "yes")
        if not good["ok"]:
            fail(key + " must be taken: " + good["error"])
    for key, value, taken in [
        ("ui_style.overlay_show_seconds", 0, True),
        ("ui_style.overlay_hide_seconds", 1.5, False),
        ("ui_style.overlay_scale_from", 0.4, False),
        ("hide_when_apps_open", [], True),
        ("hide_when_apps_open", ["com.example.Launcher"], True),
        ("hide_when_apps_open", "com.example.Launcher", False),
        ("hide_when_apps_open", [""], False),
    ]:
        if apply_layer_op({}, [], "set", key, value, "emma", "overlay")["ok"] != taken:
            fail("{} = {} must be {}".format(key, value, "taken" if taken else "refused"))
    mine = {"sounds": {"mine": {"gain": 0.1}, "tab": "mine"}}
    broken = apply_layer_op(mine, [], "unset", "sounds.mine", None, "emma", "no")
    if broken["ok"] or "sounds.tab names" not in broken["error"]:
        fail("an unset that leaves a cue naming nothing must be refused")
    added = {"key": "sounds.mine", "had_old": False, "old_value": None}
    if apply_layer_op(mine, [added], "undo")["ok"]:
        fail("and so must an undo")
    if not apply_layer_op({"sounds": {"tab": "ding"}}, [dict(added, key = "sounds.tab")], "undo")["ok"]:
        fail("a layer that did not fit can be taken back")
    for key, value in [
        ("sounds", []),
        ("sounds.send.from_hz", 39),
        ("sounds.send.to_hz", 8001),
        ("sounds.send.duration_ms", 1501),
        ("sounds.send.gain", 1.5),
        ("sounds.send.gain", "loud"),
        ("sounds.send.notes", 2.5),
        ("sounds.send.synth", 1),
        ("sounds.cancel.notes", 2),
        ("sounds.menu_open", {"parts": ["chick"]}),
        ("sounds.menu_open", {"parts": ["chick", "session_close"]}),
        ("sounds.menu_open", {"parts": ["chick", {"from_hz": 500}]}),
        ("sounds.menu_open", {"parts": ["chick", "step"], "gain": 1}),
        # As v1, a shipped cue of one part keeps its fields under the layer's, so parts beside them are refused.
        ("sounds.send", {"parts": ["chick", "step"]}),
        ("sounds.send", 3),
    ]:
        bad_sound = apply_layer_op({}, [], "set", key, value, "emma", "no")
        if bad_sound["ok"]:
            fail(key + " must be refused: " + repr(value))
    refused_font = apply_layer_op({}, [], "set", "ui_fonts.body", "Serif", "emma", "no")
    if refused_font["ok"] or refused_font["error"] != "v2's window does not apply ui_fonts yet.":
        fail("set of ui_fonts must be refused")
    cleared = apply_layer_op({"sounds": {"tab": "ding"}}, [], "unset", "sounds.tab", None, "emma", "clear")
    if not cleared["ok"] or cleared["layer"].get("sounds", None) != None:
        fail("unset of sounds.tab must still clear it")

def test_header_settings_are_checked():
    good = {"show_tabs": False, "tab_navigation_wrap": False, "tab_navigation": {"Command+J": 1},
            "ui_style": {"zoom_max": 8, "zoom_step": 0.25},
            "clock": {"visible": False, "format": "{hour24}", "weekdays": ["a"] * 7, "months": ["b"] * 12, "am": "", "pm": ""}}
    if not resolve_theme(good)["ok"]:
        fail("the header's settings can be set: " + resolve_theme(good)["error"])
    for bad in [{"show_tabs": 0}, {"reload_dashboard_keys": "Command+R"}, {"tab_navigation": []}, {"tab_navigation": {"Command+J": "next"}}, {"tab_navigation_wrap": "no"},
                {"ui_style": {"zoom_max": 8.1}}, {"ui_style": {"zoom_max": "2"}}, {"ui_style": {"zoom_step": 0}}, {"ui_style": {"zoom_min": 2}},
                {"ui_style": {"default_zoom_desktop": 3}}, {"clock": 0}, {"clock": {"weekdays": ["a"] * 6}}, {"clock": {"months": [1] * 12}}, {"clock": {"format": 7}},
                {"clock": {"am": "x" * 65}}, {"clock": {"zone": "UTC"}}]:
        if resolve_theme(bad)["ok"]:
            fail("a value the header cannot be drawn with is refused")
