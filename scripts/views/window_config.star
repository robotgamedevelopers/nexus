"""The window's shipped settings and the one way every window module reads them.

SHIPPED here and V1_LAYER_DEFAULTS in theme.star are v1.0.80's policy/rules/config.json, the client's half, value for
value. The key maps below them are the defaults v1's policy/rules/client/window.star kept in code. A person's settings
layer lies over both: client_config(layer) is the whole configuration a rule reads, so a change to the layer or to this
file is live at the next event, with no restart.

A map in SHIPPED or V1_LAYER_DEFAULTS is merged with the layer's, key by key; a map that is only a default below is
replaced whole by the layer's (v1: policy/native/src/ui_layer.rs merge, then config.get(name, default)).
"""

load("scripts/views/theme.star", "V1_LAYER_DEFAULTS")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# config.json at v1.0.80, but for the settings theme.star holds and the server's own.
SHIPPED = {
    "model_effort_keys": {"Command+M": "model", "Command+E": "effort"},
    "dashboards": {"sprint": {"style": "@sprint", "script": "@sprint", "fit_selector": ".panel.spend"}},
    "hold_on_enter": True,
    "overlay_hotkey": {"code": "Backquote", "modifiers": "Command"},
    "overlay_opacity": 1,
    "tab_labels": {"sprint": "Dashboard"},
    "tab_style": {
        "fill": "#000000",
        "height": 52,
        "ink": "#999999",
        "opacity": 1,
        "reserve_width": True,
        "selected_fill": "#86c5ff",
        "selected_ink": "#ffffff",
        "selected_opacity": 0.5,
        "selected_radius": 8,
        "selected_weight": 700,
        "tab_height": 42,
        "weight": 400,
    },
    "transcript_style": {
        "bus_ink": "#86c5ff",
        "code_background": True,
        "code_fill": "#303030",
        "code_padding": 6,
        "code_radius": 7,
        "code_size_offset": 2,
        "command_ink": "#86c5ff",
        "compaction": {
            "done": "Compacted",
            "fill": "#1479b0",
            "ink": "oklch(1 0 0)",
            "closed_all": "Closed all",
            "merging": "Merging",
            "outline": "#5cb4ef",
            "running": "Compacting…",
        },
        "fill": "#252525",
        "glyph_peak": 1,
        "glyph_seconds": 0.133333,
        "glyph_stagger": 0.018333,
        "highlight_energy": 2.5,
        "ink": "#ffffff",
        "list_gap_em": 0.4,
        "list_item_gap_lines": 0.25,
        "heading_gap_lines": 0.3,
        "lead_gap_lines": 0.5,
        "message_inks": {},
        "hidden_tool_prefixes": ["Agent:", "SendMessage:", "mcp__nexus__nexus_bus_send:", "nexus_bus_send:"],
        "hidden_notice_fragments": [
            "'s sign-in was not finished in 10 minutes:",
            " was signed in in the browser",
            "Signed in to ",
            "Signed out of ",
            "The previous harness session belongs to a different account.",
            "The previous harness session has no recorded account.",
            "This reply arrived while your latest message was still awaiting confirmation.",
            "Reply from background work that began before your message.",
            "Reply started before delivery of your latest message was confirmed.",
        ],
        "hide_mode": {"kinds": ["tool", "bus"], "notice_fragments": [], "peer_talk": "show"},
        "notice_ink": "#ffffff",
        "panel_fill": "#15171b",
        "modal_outline_width": 3,
        "modal_pulse_slowdown": 5,
        "disconnected_outline_still": True,
        "pending_outline_width": 3,
        "person_headings": "as_prompt",
        "person_bold": False,
        "person_flash_peak": 1,
        "person_flash_seconds": 0.15,
        "person_ink": "#ffffff",
        "radius": 25.2,
        "scanner_nudge_peak": 1,
        "scanner_nudge_seconds": 0.3,
        "scanner_nudge_dark_seconds": 0.055,
        "scanner_count_hold": 0.25,
        "sent_outline_width": 0,
        "show_notices": True,
        "show_tools": True,
        "status_ink": "#d8d8d8",
        "switch_email_ink": "#86c5ff",
        "tool_inks": {
            "Read": "#86c5ff",
            "Edit": "#86c5ff",
            "MultiEdit": "#86c5ff",
            "Write": "#86c5ff",
            "NotebookEdit": "#86c5ff",
            "Glob": "#86c5ff",
            "Grep": "#86c5ff",
            "LS": "#86c5ff",
            "read_file": "#86c5ff",
            "write_file": "#86c5ff",
            "edit_file": "#86c5ff",
            "apply_patch": "#86c5ff",
            "ApplyPatch": "#86c5ff",
            "list_directory": "#86c5ff",
            "list_files": "#86c5ff",
            "search_files": "#86c5ff",
            "move_file": "#86c5ff",
            "rename_file": "#86c5ff",
            "delete_file": "#86c5ff",
            "create_directory": "#86c5ff",
        },
        "tool_previews": {
            "Read": "Read {filename}",
            "read_file": "Read {filename}",
            "Write": "Write {filename}",
            "write_file": "Write {filename}",
            "Edit": "Edit {filename}",
            "MultiEdit": "Edit {filename}",
            "NotebookEdit": "Edit {filename}",
            "edit_file": "Edit {filename}",
            "delete_file": "Delete {filename}",
            "create_directory": "Create {filename}",
            "ToolSearch": "Find tool {selection}",
            "TaskStop": "Stop task",
            "TaskGet": "Get task",
            "TaskList": "List tasks",
            "TaskOutput": "Read task output",
            "TaskUpdate": "Update task",
            "TaskCreate": "Create task",
            "Monitor": "Monitor {tail_file}",
        },
        "tool_prompts": {"Bash": "$ ", "Read": ""},
        "idle_animations": True,
        "battery_animation_idle_seconds": 0,
        "goal_outline_width": 4,
        "goal_padding": 8,
        "goal_max_width_fraction": 0.3333,
        "goal_max_height_fraction": 0.3333,
        "goal_ink": "#ffffff",
        "caption_padding_x": 14.98,
        "caption_padding_y": 8.4,
        "tool_gap": 8.4,
        "tool_chevron": False,
        "tool_chevron_size": 16,
        "tool_chevron_gap": 8,
        "tool_chevron_ink": "#d8d8d8",
        "work_lines": 3,
    },
    "ui_style": {
        "image_long_press_ms": 1000,
        "image_copy_flash_ms": 150,
        "image_copy_flash_opacity": 0.25,
        "body_size": 28,
        "label_size": 24,
        "meta_size": 21,
        "terminal_size": 21,
        "connecting_text_size": 56,
        "line_pitch": 39.76,
        "entry_gap": 44.8,
        "bubble_padding_x": 29.96,
        "bubble_padding_y": 21,
        "bubble_max_percent": 66.666667,
        "person_bubble_max_percent": 50,
        "attachment_stamp_size": 72,
        "attachment_stamp_stack": 4,
        "column_inset": 16.8,
        "tool_size": 21.84,
        "tool_pitch": 28.392,
        "cursor_gap": 14,
        "footer_padding": 28,
        "action_width": 80,
        "zoom_step": 0.1,
        "zoom_min": 0.5,
        "zoom_max": 2,
        "sessions_kept_per_tab": 4,
        "default_zoom_desktop": 1,
        "default_zoom_mobile": 0.8,
        "tablet_edge": 20,
        "phone_menu_gap": 9.94,
        "phone_menu_side": 39.76,
        "phone_menu_vertical": 19.88,
        "phone_menu_row_height": 75.544,
        "phone_talk_bottom": 49.699997,
        "phone_back_edge": 19.88,
        "phone_bar_top": 9.94,
        "phone_back_size": 87.472,
        "title_scale": 1.35,
        "heading_scale": 1.15,
        "small_line_height": 1.2,
        "meta_line_height": 1.3,
        "display_line_height": 1.42,
        "normal_weight": 400,
        "heading_weight": 700,
        "letter_spacing": 0,
        "list_column_em": 0.7,
        "code_line_height": 1.3,
        "quote_line_pitch": 1.2,
        "prompt_border_width": 1,
        "output_border_width": 1,
        "insertion_caret_width": 2.5,
        "insertion_caret_min_width": 2,
        "caret_floor": 0.48,
        "selection_opacity": 0.42,
        "transcript_selection_opacity": 0.65,
        "prompt_markup_opacity": 0.5,
        "focused_outline_width": 2,
        "focused_outline_inset": 4,
        "selector_padding_lines": 0.18,
        "tab_divider_height": 2,
        "strip_border_height": 1,
        "pending_dash_length": 3,
        "pending_dash_gap": 2,
        "scanner_dim_gain": 0.09,
        "scanner_spread": 0.55,
        "scanner_share_percent": 66.666667,
        "table_corner_radius": 8,
        "table_highlight_radius": 6,
        "table_highlight_padding": 6,
        "scanner_decay_seconds": 0.35,
        "scanner_glow_radius": 9,
        "scanner_glow_strength": 0.75,
        "scanner_core": 0.7,
        "cursor_glow_radius": 6,
        "cursor_glow_strength": 0.5,
        "account_chevron_scale": 0.7,
        "account_anchor_extra_height": 4,
        "dialog_margin": 24,
        "scroll_page_fraction": 0.9,
        "dialog_width": 420,
        "dialog_inset": 120,
        "account_row_extra_height": 8,
        "highlight_sdr_pulse": 0.1,
        "highlight_sdr_flash": 0.19,
        "highlight_hdr_floor": 0.1,
        "highlight_hdr_pulse": 0.1,
        "highlight_hdr_flash": 1.25,
        "glyph_birth_spacing": 0.008,
        "selection_pulse_amplitude": 0.25,
        "window_width": 1000,
        "window_height": 780,
        "clock_size": 28,
        "clock_margin_right": 22.4,
        "clock_margin_left": 16,
        "notch_margin": 12,
        "notch_min_lane_width": 280,
        "clock_offset_y": 0,
        "bold_weight": 700,
        "cursor_busy_dim_lightness": 0.66,
        "cursor_busy_dim_chroma": 0.1,
        "cursor_busy_dim_hue": 235,
        "cursor_busy_bright_lightness": 0.86,
        "cursor_busy_bright_chroma": 0.1,
        "cursor_busy_bright_hue": 235,
        "cursor_working_lightness": 0.76,
        "cursor_working_chroma": 0.16,
        "cursor_working_hue": 62,
        "cursor_idle_lightness": 0.5,
        "cursor_idle_chroma": 0.15,
        "cursor_idle_hue": 262,
        "cursor_down_lightness": 0.62,
        "cursor_down_chroma": 0.21,
        "cursor_down_hue": 27,
        "cursor_lost_lightness": 0.42,
        "cursor_lost_chroma": 0,
        "cursor_lost_hue": 0,
        "notification_interval_seconds": 60,
        "credits_outline_width": 1,
        "dashboard_retry_seconds": 10,
        "overlay_show_seconds": 0.12,
        "overlay_hide_seconds": 0.12,
        "overlay_scale_from": 0.98,
    },
    "ui_colors": {
        "image_copy_flash": "#ffffff",
        "background": "#0c0f13",
        "output_border": "#282a2e",
        "control_hover": "#303030",
        "control_divider": "#373737",
        "control_ink": "#f3f3f3",
        "control_muted_ink": "#9e9e9e",
        "control_faint_ink": "#8c8c8c",
        "clock_ink": "#f3f3f3",
        "connecting_ink": "#ffffff",
        "find_match": "#5c4a12",
        "find_current": "#c77a1a",
        "credits_fill": "#831a18",
        "credits_outline": "#ea3d38",
        "credits_ink": "#ffffff",
        "switch_fill": "#1479b0",
        "switch_outline": "#5cb4ef",
        "switch_ink": "#ffffff",
        "table_highlight_ink": "#0c0f13",
    },
    "ui_keys": {
        "submit": "Enter",
        "queue": "Command+Enter",
        "force_send": "Command+Shift+Enter",
        "paste": "Command+V",
        "copy": "Command+C",
        "cut": "Command+X",
        "remove_attachment": "Backspace",
        "confirm": "Enter",
        "dismiss": "Escape",
        "previous": "ArrowUp",
        "next": "ArrowDown",
        "history_previous": "ArrowUp",
        "history_next": "ArrowDown",
    },
    "ui_flags": {
        "image_quote": True,
        "image_copy": True,
        "image_copy_rich": True,
        "overlay_blur": False,
        "overlay_accessory": True,
        "protect_overlay_focus": True,
        "dashboard_background_updates": True,
        "opaque_history_backdrop": False,
        "mobile_top_dialogs": True,
        "mobile_tap_ends_editing": True,
        "mobile_full_width_replies": True,
        "foreground_priority": True,
        "notch_aware": True,
        "performance_recording": True,
        "notifications": True,
        "mac_mode": True,
        "notification_sound": True,
        "notification_when_active": True,
        "session_menu_wrap_sessions": True,
        "session_menu_follows_tab_step": True,
        "archive_clean_session_without_asking": True,
        "session_menu_repeats": True,
        "prompt_history": True,
        "prompt_history_repeat": True,
        "paste_as_quote": True,
        "paste_link_plain": True,
        "selector_wrap": True,
    },
    "ui_fonts": {"ui": "", "mono": ""},
    "ui_scroll": {
        "touch_slop": 10,
        "link_slop": 3,
        "fling_min_speed": 50,
        "velocity_window_seconds": 0.1,
        "coast_decay_per_ms": 0.99,
        "hold_pixels_per_second": 2000,
        "hold_tap_seconds": 0.08,
        "spring_omega": 16,
        "bump_pixels": 24,
        "rubber_band_coefficient": 0.55,
        "settle_pixels": 0.5,
        "settle_speed": 10,
        "coast_max_seconds": 2,
        "spring_max_seconds": 1,
    },
    "ui_palette": {},
}

# The window's own keys on every tab, by what they do. A person rebinds or unbinds any with window_keys, the whole map
# ({"<chord>": "<action>"}); /help shows what is bound. On an AI's tab close_tab archives the session it shows.
WINDOW_KEYS = {
    "Command+1": "tab_1",
    "Command+2": "tab_2",
    "Command+3": "tab_3",
    "Command+4": "tab_4",
    "Command+5": "tab_5",
    "Command+6": "tab_6",
    "Command+7": "tab_7",
    "Command+8": "tab_8",
    "Command+9": "tab_9",
    "Command+0": "tab_10",
    "Command+=": "zoom_in",
    "Command+Shift++": "zoom_in",
    "Command+-": "zoom_out",
    "Command+T": "open_terminal",
    "Command+Shift+T": "reopen_terminal",
    "Command+N": "new_session",
    "Command+ArrowUp": "previous_session",
    "Command+ArrowDown": "next_session",
    "Command+W": "close_tab",
    "Command+L": "archived_sessions",
    "Command+Escape": "stop",
}

# The window actions that still run while the session menu is open; each closes it (a tab key carries it along). Every
# other key is the open menu's.
SESSION_MENU_PASSES = ["new_session", "archive_session", "select_tab"]

TAB_NAVIGATION = {"Command+ArrowLeft": -1, "Command+ArrowRight": 1}
TAB_REORDER = {"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1}
MODEL_EFFORT_KEYS = {"Command+M": "model", "Command+E": "effort"}
HIDE_MODE_KEYS = ["Command+H"]
RELOAD_DASHBOARD_KEYS = []   # none: a page that failed to load tries again by itself
LIMIT_CHOICE_KEYS = {"account": "Command+Shift+A", "model": "Command+Shift+O"}
ACCOUNT_PICKER_KEYS = {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"}
TRANSCRIPT_SCROLL_KEYS = {
    "Command+Option+ArrowUp": "top",
    "Command+Option+ArrowDown": "bottom",
    "Control+ArrowUp": "top",
    "Control+ArrowDown": "bottom",
    "PageUp": "page_up",
    "PageDown": "page_down",
}
PROMPT_SELECTION_SHORTCUTS = {"Command+Shift+ArrowLeft": "start", "Command+Shift+ArrowRight": "end"}
CLEAR_DRAFT_KEYS = ["Command+Backspace", "Command+Delete"]
OUTPUT_SELECTION_KEYS = {"Shift+ArrowUp": "previous", "Shift+ArrowDown": "next", "Escape": "dismiss", "Enter": "quote"}
COPY_MESSAGE_KEYS = ["Command+Shift+C"]
FIND_KEYS = {"Command+F": "open", "Command+G": "next", "Command+Shift+G": "previous"}
FIND_BAR_KEYS = {"Enter": "next", "Shift+Enter": "previous", "Escape": "close"}
OVERLAY_HOTKEY = {"modifiers": "Command", "code": "Backquote"}

def _merge(base, over):
    out = dict(base)
    for key, value in over.items():
        if type(out.get(key)) == "dict" and type(value) == "dict":
            out[key] = _merge(out[key], value)
        else:
            out[key] = value
    return out

_SHIPPED_CONFIG = _merge(V1_LAYER_DEFAULTS, SHIPPED)

def client_config(layer = {}):
    """The shipped settings with a person's layer over them, as v1's rules read their config."""
    return _merge(_SHIPPED_CONFIG, layer if type(layer) == "dict" else {})

def text_steps(state, config, by = 0):
    """The text scale's steps from 1, `by` more: the person's (state "text"), or where a window begins, within how far the
    text goes (v1.0.80: src/ui_settings.h stepsDown, stepsUp, defaultSteps)."""
    ui = config["ui_style"]
    steps = state.get("text", {}).get("steps")
    if steps == None:
        mobile = state.get("window", {}).get("platform") in ["ios", "android"]
        begins = (ui["default_zoom_mobile" if mobile else "default_zoom_desktop"] - 1) / ui["zoom_step"]
        steps = int(begins + 0.5) if begins >= 0 else -int(0.5 - begins)
    low = -int((1 - ui["zoom_min"]) / ui["zoom_step"] + 0.0001)
    high = int((ui["zoom_max"] - 1) / ui["zoom_step"] + 0.0001)
    return max(low, min(max(low, min(steps, high)) + by, high))

def text_scale(state, config):
    """How large text is drawn, 1 as shipped (v1.0.80: src/ui_settings.h scale)."""
    ui = config["ui_style"]
    return max(ui["zoom_min"], min(1 + text_steps(state, config) * ui["zoom_step"], ui["zoom_max"]))

# Chords. A chord is a key with its modifiers, modifiers first: "Command+Shift+C". Modifiers go by key position:
# Command is the key left of the space bar (Command on a Mac, Alt on a PC keyboard) and Option the key left of that
# (Option on a Mac, the Windows key on a PC). The key is one printable character, a letter in capitals, or a name below.
KEY_NAMES = [
    "ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown", "Home", "End", "PageUp", "PageDown", "Enter", "Escape",
    "Backspace", "Delete", "Tab", "Insert", "Shift", "Control", "Alt", "Meta", "CapsLock", "NumLock", "Fn",
    "ContextMenu", "Help", "Clear", "Dead", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    "F13", "F14", "F15", "F16", "F17", "F18", "F19", "F20", "GoBack",
]
_MODIFIER_ORDER = ["Command", "Option", "Control", "Shift"]

def pc_keys(platform):
    """Whether the platform has a PC keyboard: Linux and Windows. macOS, iPad and a caller that names none have a Mac's."""
    return platform in ["linux", "windows"]

def normal_chord(chord, platform = "macos"):
    """The one spelling of a chord, which the engine's translator (app/engine/window_keys.h) also gives; "" for a chord
    with a modifier or a key that is none, which binds nothing (v1.0.80: src/window_app.cpp chord)."""
    if type(chord) != "string":
        return ""
    pc = pc_keys(platform)
    by_position = {
        "Command": "Command", "Option": "Option", "Control": "Control", "Shift": "Shift",
        "Alt": "Command" if pc else "Option", "Super": "Option" if pc else "Command",
    }
    held = []
    for _ in range(len(chord)):
        at = chord.find("+")
        if len(chord) <= 1 or at < 0:
            break
        modifier = by_position.get(chord[:at])
        if modifier == None:
            return ""
        held.append(modifier)
        chord = chord[at + 1:]
    if not (len(chord) == 1 and " " <= chord and chord <= "~") and chord not in KEY_NAMES:
        return ""
    return "+".join([m for m in _MODIFIER_ORDER if m in held] + [chord])

def prompt_style(config):
    """prompt_style with the caret's curve: [fraction of the cycle, level] points, eased between unless caret_motion is
    "linear"."""
    style = dict(config.get("prompt_style", {}))
    if "caret_curve" not in style:
        seconds = style.get("caret_seconds", 1.5)
        top = min(style.get("caret_hold", 0.1) / seconds, 0.45)
        bottom = min(style.get("caret_bottom_hold", style.get("caret_hold", 0.1)) / seconds, 0.45)
        rise = (1.0 - top - bottom) / (1.0 + style.get("caret_fall_ratio", 0.5))
        points = [[0, 0], [rise, 1]]
        if top > 0:
            points.append([rise + top, 1])
        if bottom > 0:
            points.append([1.0 - bottom, 0])
        style["caret_curve"] = points + [[1, 0]]
    if "caret_motion" not in style:
        style["caret_motion"] = "ease"
    return style

def mac_mode(config):
    """Whether a PC keyboard's text fields edit as a Mac's, by key position (ui_flags.mac_mode); nothing on a Mac."""
    return config.get("ui_flags", {}).get("mac_mode", True)

def ui_keys(config, platform = "macos"):
    """The prompt's and the dialogs' own keys. With mac mode off on a PC keyboard, copy, cut and paste are Control's."""
    keys = dict(config.get("ui_keys", {}))
    if pc_keys(platform) and not mac_mode(config):
        for name, default in [("copy", "Command+C"), ("cut", "Command+X"), ("paste", "Command+V")]:
            chord = keys.get(name, default)
            if chord.startswith("Command+"):
                keys[name] = "Control+" + chord[len("Command+"):]
    return keys

def send_chords(config):
    """The three chords that send from the prompt: Enter, the full send and the force full send, as bound."""
    keys = config.get("ui_keys", {})
    return [keys.get("submit", "Enter"), keys.get("queue", "Command+Enter"), keys.get("force_send", "Command+Shift+Enter")]

# The tests here and in window_rules.star read no shipped key or value, so that changing one is never refused.

def test_layer_lies_over_the_shipped_settings():
    config = client_config({"find_keys": {"Command+J": "open"}, "copy_message_keys": ["Command+Y"]})
    if config["find_keys"] != dict(client_config({})["find_keys"], **{"Command+J": "open"}):
        fail("a shipped map keeps its keys under the layer's")
    if config["copy_message_keys"] != ["Command+Y"]:
        fail("a list is replaced")
    if client_config({}) != _SHIPPED_CONFIG:
        fail("the shipped settings stand with no layer")

def test_text_scale():
    config = client_config({"ui_style": {"zoom_step": 0.25, "zoom_min": 0.5, "zoom_max": 2, "default_zoom_desktop": 1, "default_zoom_mobile": 0.75}})
    def at(steps):
        return {"text": {"steps": steps}} if steps != None else {}
    if [text_scale(at(s), config) for s in [None, 0, 1, -1, 4, -2]] != [1, 1, 1.25, 0.75, 2, 0.5]:
        fail("the scale is its steps from 1")
    if [text_steps(at(s), config, by) for s, by in [(9, 0), (-9, 0), (9, -1), (4, 1), (-2, -1), (None, 1)]] != [4, -2, 3, 4, -2, 1]:
        fail("the steps stop where the text does, and step back from there")
    if text_steps({"window": {"platform": "ios"}}, config) != -1:
        fail("a phone begins smaller")

def test_normal_chord():
    for chord, platform, want in [
        ("Command+Shift+C", "macos", "Command+Shift+C"),
        ("Shift+Command+C", "macos", "Command+Shift+C"),
        ("Command+Shift++", "macos", "Command+Shift++"),
        ("Command+-", "macos", "Command+-"),
        ("Super+T", "macos", "Command+T"),
        ("Alt+T", "linux", "Command+T"),
        ("Super+ArrowUp", "windows", "Option+ArrowUp"),
        ("Enter", "macos", "Enter"),
        ("+", "macos", "+"),
        ("Hyper+T", "macos", ""),
        ("Command+Nothing", "macos", ""),
        ("", "macos", ""),
    ]:
        if normal_chord(chord, platform) != want:
            fail("chord " + repr(chord) + " on " + platform + ": " + repr(normal_chord(chord, platform)))
