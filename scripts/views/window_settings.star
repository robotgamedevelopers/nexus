"""What the window's settings may be: the check every change of the person's layer passes before it is kept, and every layer
before it is drawn with.

The server (app/broker/ui_tool.cpp, nexus_ui) calls check_locked, window_applies, check_layer and settings_shown; the window
(app/engine/window_layer.cpp) calls check_layer for a layer it has not met, and goes on with the last good one when it is
refused.

A layer is checked as v1.0.80 checked one (src/window_app.cpp windowPolicyProblem, readWindow): the window's rules are
asked for their whole answer for an AI's tab, a dashboard and a terminal, and every value in it must be one the window can
draw with. The words of a refusal are v1's. What v1.0.80 itself said to some five thousand changes is recorded beside the
test (tests/fixtures/v1-parity/window-settings).
"""

load("scripts/views/theme.star", "PALETTES", "cue_parts", "is_hex_color", locked_rule = "check_locked")
load("scripts/views/window_config.star", "WINDOW_KEYS", "client_config", "normal_chord")
load("scripts/views/window_reply.star", "reply_types")
load("scripts/views/window_rules.star", "window_action_acts", "window_answer")
load("scripts/views/window_tabs.star", "kit_theme")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# ---- What each field may be: a range (both ends taken), "colour" (#rrggbb), "flag", "motion" or "curve" -----------------
# v1 held 0.1 and 0.2 of prompt_style.caret_aspect and transcript_style.pending_text_seconds in single precision, just
# above them, so the numbers themselves are refused, as there.

_MESSAGE_CARD = {
    "fill": "colour", "ink": "colour", "email_ink": "colour", "text_size": (12, 72), "selector_width_em": (6, 80),
    "ask_width_em": (6, 120), "backdrop_opacity": (0, 1), "vertical_extension": (0, 50), "side_extension": (0, 50),
    "row_height": (1, 4), "row_gap": (0, 4), "visible_rows": (1, 40), "heading_gap": (0, 4),
    "unselected_weight": (100, 900), "selected_radius": (0, 64), "email_weight": (100, 900),
    "selected_opacity": (0, 1), "selected_fill": "colour", "selected_ink": "colour", "radius": (0, 64),
}
_TRANSCRIPT_STYLE = {
    "scanner_motion": "motion", "idle_animations": "flag", "battery_animation_idle_seconds": (0, 3600),
    "goal_outline_width": (0, 16), "goal_gap": (0, 128), "goal_max_height_percent": (1, 80),
    "goal_min_height": (0, 1024), "goal_padding": (0, 64), "goal_max_width_fraction": (0.05, 1),
    "goal_max_height_fraction": (0.05, 1), "goal_ink": "colour", "goal_fill": "colour", "caption_padding_x": (0, 128),
    "caption_padding_y": (0, 128), "tool_gap": (0, 128), "tool_chevron": "flag", "tool_chevron_size": (4, 64),
    "tool_chevron_gap": (0, 64), "tool_chevron_ink": "colour", "work_lines": (1, 20), "fill": "colour",
    "ink": "colour", "glyph_stagger": (0, 0.3), "glyph_peak": (1, 8), "glyph_seconds": (0.05, 3),
    "person_bold": "flag", "person_flash_peak": (1, 8), "person_flash_seconds": (0.05, 3), "scanner_curve": "curve",
    "scanner_pause": (0, 3), "scanner_ease": (0.005, 2), "scanner_fade": (0.005, 3), "scanner_gap": (0, 128),
    "highlight_seconds": (0.4, 10), "flash_seconds": (0.04, 2), "highlight_energy": (0, 4), "scanner_ink": "colour",
    "scanner_seconds": (0.4, 10), "scanner_pulse_floor": (0, 1), "scanner_peak": (1, 8), "scanner_nudge_peak": (0, 1),
    "scanner_nudge_seconds": (0.05, 2), "scanner_nudge_dark_seconds": (0, 2), "scanner_count_hold": (0, 3),
    "person_ink": "colour", "bus_ink": "colour", "read_path_ink": "colour", "command_ink": "colour",
    "code_ink": "colour", "code_fill": "colour", "code_background": "flag", "code_size_offset": (-8, 32),
    "code_padding": (0, 32), "code_radius": (0, 64), "panel_fill": "colour", "link_ink": "colour",
    "switch_email_ink": "colour", "notice_ink": "colour", "status_ink": "colour", "sent_outline_ink": "colour",
    "sent_outline_width": (0, 8), "pending_text_pulse": (0, 0.5), "pending_text_seconds": (0.2000001, 30),
    "pending_dash_seconds": (0, 60), "pending_outline_width": (0, 8), "modal_outline_width": (0, 8),
    "modal_pulse_slowdown": (1, 20), "disconnected_outline_still": "flag", "radius": (0, 64), "show_notices": "flag",
    "show_tools": "flag", "list_item_gap_lines": (0, 4), "heading_gap_lines": (0, 4), "lead_gap_lines": (0, 4),
    "list_gap_em": (0, 4), "reply_width": (1, 100), "reply_measure": (1, 400), "markdown": "flag",
    "conversation_panel": "flag",
}
_TAB_STYLE = {
    "fill": "colour", "ink": "colour", "divider": "colour", "selected_fill": "colour", "selected_ink": "colour",
    "opacity": (0, 1), "selected_opacity": (0, 1), "selected_radius": (0, 64), "weight": (100, 900),
    "selected_weight": (100, 900), "height": (12, 256), "tab_height": (10, 256), "gap": (0, 128), "leading": (0, 128),
    "reserve_width": "flag",
}
_ACCOUNT_MENU = {
    "row_height": (44, 128), "gap": (0, 64), "padding_x": (0, 64), "radius": (0, 64), "max_width_em": (4, 80),
    "tab_move_bias": (0.25, 4), "tab_move_threshold": (4, 128), "dialog_text_em": (4, 80), "hover_opacity": (0, 1),
    "join": "flag", "join_radius": (0, 64), "fill": "colour", "ink": "colour", "hover_fill": "colour",
    "mark_ink": "colour",
}
_PROMPT_STYLE = {
    "fill": "colour", "border": "colour", "ink": "colour", "selection": "colour", "width": (10, 100),
    "radius": (0, 128), "padding_x": (0, 128), "height": (1, 256), "gap": (0, 128), "max_lines": (1, 64),
    "caret_ink": "colour", "caret_offset_y": (-16, 16), "caret_gap": (0, 32), "caret_height": (1, 28),
    "caret_radius": (0, 32), "caret_curve": "curve", "caret_motion": "motion", "caret_hold": (0, 0.35),
    "caret_fall_ratio": (0.1, 4), "caret_seconds": (0.4, 10), "caret_aspect": (0.1000001, 4), "text_peak": (1, 8),
    "caret_peak": (1, 8), "bold": "flag",
}

# transcript_style's fields that are read by hand below.
_TRANSCRIPT_OTHERS = [
    "message_inks", "goal_label", "hidden_notice_fragments", "hidden_tool_prefixes", "hide_mode", "tool_previews",
    "tool_prompts", "tool_inks", "person_headings", "compaction",
]
_PALETTE_SLOTS = [
    "accent", "accentWeak", "textSelection", "accentText", "accentHover", "accentPress", "success", "warning",
    "danger", "bg0", "bg1", "bg2", "bg3", "bg4", "bgViewport", "line1", "line2", "line3", "text1", "text2",
    "text3", "text4", "textInverse", "hudFill", "hudBorder", "axisX", "axisY", "axisZ", "axisW",
]
_CUES = [
    "copy", "tab", "select", "confirm", "open", "close", "session_close", "menu_open", "menu_close",
    "session_menu_open", "modal_open", "dialog", "cancel", "startup", "step", "discard", "hold", "send", "nudge",
    "session_new", "ready",
]

# Every ui_style is 0 to 4096; these are narrower, and are refused together (_TOGETHER). Single precision again: 0.01 is
# just under the 0.01 that scanner_spread needs.
_UI_STYLE = {
    "dashboard_retry_seconds": (1, 4096), "credits_outline_width": (0, 16), "overlay_show_seconds": (0, 1),
    "overlay_hide_seconds": (0, 1), "overlay_scale_from": (0.5, 1), "body_size": (1, 4096), "line_pitch": (1, 4096),
    "tool_pitch": (1, 4096), "zoom_step": (0.0100001, 1), "zoom_min": (0.1, 1), "zoom_max": (1, 8),
    "bubble_max_percent": (1, 100), "person_bubble_max_percent": (1, 100), "action_width": (1, 100),
    "selection_opacity": (0, 1), "transcript_selection_opacity": (0, 1), "prompt_markup_opacity": (0, 1),
    "scanner_spread": (0.0100001, 4096), "scanner_decay_seconds": (0, 3), "scanner_share_percent": (1, 100),
    "scanner_glow_radius": (0, 64), "scanner_glow_strength": (0, 1), "scanner_core": (0, 1), "cursor_glow_radius": (0, 64),
    "cursor_glow_strength": (0, 1), "window_width": (100, 4096), "window_height": (100, 4096), "tablet_edge": (0, 200),
    "sessions_kept_per_tab": (0, 64), "caret_floor": (0, 1), "selection_pulse_amplitude": (0, 1),
}
# What Prax can draw of a ui_style, where that is less than 0 to 4096. v1 took the rest and drew something or nothing with
# it; here the whole frame would be refused and the change never seen, so it is refused with the reason. The factors are
# what fits at the shipped sizes. app_window_prax_settings_test draws every value that is left.
_DRAWN = dict({
    "body_size": (0, 1000), "label_size": (0.01, 1000), "meta_size": (0.01, 1000), "tool_size": (0.01, 1000),
    "clock_size": (0.01, 1000), "heading_scale": (0.01, 30), "title_scale": (0.01, 30), "line_pitch": (0, 4000),
    "tool_pitch": (0, 4000), "code_line_height": (0.01, 100), "small_line_height": (0.01, 100),
    "meta_line_height": (0.01, 100), "display_line_height": (0.01, 100), "normal_weight": (1, 1000),
    "heading_weight": (1, 1000), "letter_spacing": (0, 100), "list_column_em": (0, 3500), "quote_line_pitch": (0, 3500),
    "highlight_sdr_pulse": (0, 10), "highlight_sdr_flash": (0, 10), "image_copy_flash_opacity": (0, 1),
    "scanner_dim_gain": (0, 1), "scroll_page_fraction": (0, 10), "glyph_birth_spacing": (0, 3600),
}, **{
    "cursor_" + name + "_" + part: (0, most)
    for name in ["busy_dim", "busy_bright", "working", "idle", "down", "lost"]
    for part, most in [("lightness", 1), ("chroma", 1), ("hue", 360)]
})
# ui_scroll's are above 0 and at most 10000, and these narrower.
_UI_SCROLL = {
    "coast_decay_per_ms": (0, 0.9999999), "touch_slop": (1, 64), "link_slop": (1, 64), "fling_min_speed": (1, 10000),
    "velocity_window_seconds": (0.001, 1),
}
_TOGETHER = "the ui_style and ui_scroll values together (a zoom, size or time out of its range)"

# The settings v1 took as any kind of value and its rules then failed on, once the card or the tab that reads them was
# there.
_KINDS = {
    "account_menu": "dict", "account_picker_keys": "dict", "account_switch_keys": "dict", "close_session": "dict", "command_help": "dict",
    "find_bar_keys": "dict", "help": "dict", "limit_choice_keys": "dict", "output_selection_keys": "dict", "phone": "dict",
    "prompt_style": "dict", "quote_style": "dict", "tab_labels": "dict", "transcript_style": "dict",
}

_TRANSCRIPT_WORDS = (
    "transcript_style needs #RRGGBB colors (fill, ink, person_ink, notice_ink, status_ink, switch_email_ink), " +
    "radius from 0 to 64 and boolean show_notices and show_tools"
)
_CARD_WORDS = "message_card needs #RRGGBB fill, ink and email_ink, text_size from 12 to 72, and radius from 0 to 64"
_HIDE_MODE_WORDS = (
    "transcript_style.hide_mode must be an object with \"kinds\" (an array of \"tool\", \"bus\" and \"notice\"), " +
    "\"notice_fragments\" (an array of at most 32 nonempty strings, each at most 256 bytes) and \"peer_talk\" (\"fold\" or \"show\")"
)
_COMPACTION_WORDS = (
    "transcript_style.compaction must be an object with \"fill\", \"outline\" and \"ink\" (\"oklch(L C H)\" or \"#rrggbb\") and " +
    "\"running\", \"done\", \"merging\" and \"closed_all\" (nonempty strings of at most 64 bytes, one line)"
)
_FLAG_WORDS = (
    "prompt_query, prompt_command, show_tabs, reorder_tabs, draft_commands_only, focus_prompt and voice_mic must each be " +
    "true or false"
)
_CONTROL = [chr(c) for c in range(32)] + [chr(127)]

def _bad(where):
    return where + " has a value the window cannot take"

def _number(v):
    return type(v) in ["int", "float"]

def _within(v, bounds):
    return _number(v) and bounds[0] <= v and v <= bounds[1]

def _colour(v):
    return is_hex_color(v) and len(v) == 7

def _text(v, most, least = 0):
    """A text of `least` to `most` bytes, as the window counts them."""
    if type(v) != "string" or len(v) > most or (least and not v):
        return False
    if len(v) * 4 <= most:
        return True
    size = 0
    for c in v.elems():
        size += 1 if c <= "\u007f" else 2 if c <= "\u07ff" else 3 if c <= "\uffff" else 4
    return size <= most

def _one_line(v, most):
    return _text(v, most, 1) and not any([c in v for c in _CONTROL])

def _texts(v, count, most):
    return type(v) == "list" and len(v) <= count and all([_text(item, most, 1) for item in v])

def _curve(points):
    """[[time, level], ...] from time 0 to 1, each later than the last, levels from 0 to 1."""
    if type(points) != "list" or len(points) < 2 or len(points) > 64:
        return False
    last = None
    for point in points:
        if type(point) != "list" or len(point) != 2 or not _within(point[0], (0, 1)) or not _within(point[1], (0, 1)):
            return False
        if last != None and point[0] <= last:
            return False
        last = point[0]
    return points[0][0] == 0 and points[-1][0] == 1

def _fits(v, want):
    if type(want) == "tuple":
        return _within(v, want)
    if want == "colour":
        return _colour(v)
    if want == "flag":
        return type(v) == "bool"
    if want == "motion":
        return v in ["ease", "linear"]
    return _curve(v)

def _section_fits(section, fields):
    """Whether each field of `fields` that the section has is what it may be. A section may have others, which nothing reads."""
    return type(section) == "dict" and all([_fits(section[name], want) for name, want in fields.items() if name in section])

def _digits(text):
    """A plain decimal number, or None."""
    parts = text.split(".")
    whole = parts[0]
    if len(parts) > 2 or not (whole + "".join(parts[1:])).isdigit():
        return None
    return float(text)

def _any_colour(v):
    """#rrggbb or oklch(L C H)."""
    if type(v) != "string" or not (v.startswith("oklch(") and v.endswith(")")):
        return _colour(v)
    parts = [_digits(p) for p in v[len("oklch("):-1].split(" ") if p]
    return len(parts) == 3 and None not in parts and parts[0] <= 1 and parts[1] <= 0.5

# ---- The parts of the answer ---------------------------------------------------------------------------------------------

def _transcript_problem(style):
    if type(style) != "dict":
        return "transcript_style must be an object"
    for name in style:
        if name not in _TRANSCRIPT_STYLE and name not in _TRANSCRIPT_OTHERS:
            return "unknown transcript_style field: " + name
    if not _text(style.get("goal_label", ""), 256):
        return "goal_label must be a string of at most 256 bytes"
    if style.get("scanner_motion", "ease") not in ["ease", "linear"]:
        return "transcript_style.scanner_motion must be \"ease\" or \"linear\""
    for name in ["hidden_notice_fragments", "hidden_tool_prefixes"]:
        if not _texts(style.get(name, []), 32, 256):
            return name + " must be an array of at most 32 nonempty strings, each at most 256 bytes"
    if style.get("person_headings", "headings") not in ["as_prompt", "headings"]:
        return "transcript_style.person_headings must be \"as_prompt\" or \"headings\""
    hide = style.get("hide_mode", {})
    if (type(hide) != "dict" or any([name not in ["kinds", "notice_fragments", "peer_talk"] for name in hide]) or
        hide.get("peer_talk", "fold") not in ["fold", "show"] or type(hide.get("kinds", [])) != "list" or
        any([kind not in ["tool", "bus", "notice"] for kind in hide.get("kinds", [])]) or
        not _texts(hide.get("notice_fragments", []), 32, 256)):
        return _HIDE_MODE_WORDS
    compaction = style.get("compaction", {})
    if type(compaction) != "dict":
        return _COMPACTION_WORDS
    for name, value in compaction.items():
        if name in ["fill", "outline", "ink"]:
            good = _any_colour(value)
        else:
            good = name in ["running", "done", "merging", "closed_all"] and _text(value, 64, 1) and "\n" not in value
        if not good:
            return _COMPACTION_WORDS
    inks = style.get("message_inks", {})
    if type(inks) != "dict" or not all([_colour(ink) for ink in inks.values()]):
        return "the window's answer is not valid (docs/policy.md)"
    inks = style.get("tool_inks", {})
    if type(inks) != "dict":
        return "tool_inks must map tool names to #RRGGBB colors"
    if not all([_colour(ink) for ink in inks.values()]):
        return "tool_inks needs #RRGGBB colors"
    for name in ["tool_prompts", "tool_previews"]:
        texts = style.get(name, {})
        if type(texts) != "dict":
            return name + " must map tool names to strings"
        for tool, text in texts.items():
            if type(text) != "string":
                return name + " needs a string for " + tool
    return "" if _section_fits(style, _TRANSCRIPT_STYLE) else _TRANSCRIPT_WORDS

def _ui_problem(answer):
    """The ui_ sections: every field one the window has, each what it may be, then the values that hold together."""
    sections = {name: answer[name] for name in ["ui_style", "ui_colors", "ui_text", "ui_keys", "ui_flags", "ui_fonts", "ui_scroll"]}
    if any([type(section) != "dict" for section in sections.values()]):
        return "ui_style, ui_colors, ui_text, ui_keys, ui_flags, ui_fonts and ui_scroll must each be an object"
    shipped = client_config({})
    for name, section in sections.items():
        for field in section:
            # hide_on_blur is retired: ignored where an older layer still has it.
            if field not in shipped[name] and name + "." + field != "ui_flags.hide_on_blur":
                return name + "." + field + " is no setting the window knows"
    for name, section in sections.items():
        for field in shipped[name]:
            v = section[field]
            if name == "ui_style":
                good = _within(v, (0, 4096)) and (field not in _DRAWN or _within(v, _DRAWN[field]))
            elif name == "ui_colors":
                good = _colour(v)
            elif name == "ui_flags":
                good = type(v) == "bool"
            elif name == "ui_scroll":
                good = _within(v, (0, 10000)) and v > 0
            else:
                good = _text(v, 4096) and (name != "ui_keys" or v == "" or normal_chord(v) != "")
            if not good:
                return _bad(name + "." + field)
    style = sections["ui_style"]
    if not _section_fits(sections["ui_scroll"], _UI_SCROLL) or not _section_fits(style, _UI_STYLE):
        return _TOGETHER
    zooms = (style["zoom_min"], style["zoom_max"])
    return "" if _within(style["default_zoom_desktop"], zooms) and _within(style["default_zoom_mobile"], zooms) else _TOGETHER

def _clock_fits(clock):
    if type(clock) != "dict":
        return False
    for name, count in [("weekdays", 7), ("months", 12)]:
        names = clock.get(name, [""] * count)
        if type(names) != "list" or len(names) != count or not all([_text(n, 64) for n in names]):
            return False
    return _text(clock.get("am", ""), 64) and _text(clock.get("pm", ""), 64)

def _surface_problem(answer):
    if type(answer["sounds"]) != "dict":
        return _bad("sounds")
    for cue in _CUES:
        if "error" in cue_parts(answer["sounds"], cue):
            return _bad("sounds." + cue)
    if not _texts(answer["notification_quiet_ais"], 256, 64):
        return _bad("notification_quiet_ais")
    if not _texts(answer["hide_when_apps_open"], 64, 255):
        return _bad("hide_when_apps_open")
    if not _section_fits(answer["tab_style"], _TAB_STYLE):
        return _bad("tab_style")
    if not _section_fits(answer["account_menu"], _ACCOUNT_MENU) or not _text(answer["account_menu"].get("mark", ""), 16):
        return _bad("account_menu")
    palette = answer["ui_palette"]
    if type(palette) != "dict" or any([slot not in _PALETTE_SLOTS or not is_hex_color(ink) for slot, ink in palette.items()]):
        return _bad("ui_palette")
    problem = _ui_problem(answer)
    if problem:
        return problem
    if not _clock_fits(answer["clock"]):
        return _bad("clock")
    if not _text(answer["clock_text"], 256):
        return _bad("clock_text")
    if not _section_fits(answer["prompt_style"], _PROMPT_STYLE):
        return _bad("prompt_style")
    if type(answer["show_tabs"]) != "bool" or type(answer["reorder_tabs"]) != "bool":
        return _FLAG_WORDS
    return ""

_MODAL_FIELDS = ["address", "secret", "held"]
_MODAL_ACTIONS = ["archive_session", "clear_session", "logout", "server", "secret", "vault"]

def _modal_problem(modal):
    if type(modal) != "dict":
        return "must be an object under a short id"
    if not _one_line(modal.get("title"), 256):
        return "needs a title of 1 to 256 bytes of one line"
    lines = modal.get("lines", [])
    if type(lines) != "list" or len(lines) > 4:
        return "lines must be a list of at most 4 texts"
    if not all([_text(line, 1024, 1) for line in lines]):
        return "each line is 1 to 1024 bytes"
    fields = modal.get("fields", [])
    if type(fields) != "list" or len(fields) > 1:
        return "fields must be a list of at most one field"
    for field in fields:
        if type(field) != "dict":
            return "a field is an object with a kind"
        if field.get("kind") not in _MODAL_FIELDS:
            return "a field's kind must be \"address\", \"secret\" or \"held\""
        if "placeholder" in field and not _one_line(field["placeholder"], 256):
            return "a field's placeholder is 1 to 256 bytes of one line"
    if "buttons" in modal:
        return "a modal has no buttons: Enter answers it and Escape backs out; take \"buttons\" out"
    for name in ["own_cue", "cancel_cue", "open_cue"]:
        if type(modal.get(name, True)) != "bool":
            return name + " must be a boolean"
    for name, values in [("accept_cue", ["confirm", "select"]), ("title_align", ["center", "left"]), ("title_size", ["large", "body"])]:
        if name in modal and modal[name] not in values:
            return "{} must be \"{}\" or \"{}\"".format(name, values[0], values[1])
    action = modal.get("action", "")
    if action not in _MODAL_ACTIONS:
        shown = action[:64] if type(action) == "string" else ""
        return "action \"" + shown + "\" is not one the window knows (archive_session, logout, server, secret, vault)"
    if fields and action not in ["server", "secret", "vault"]:
        return "only the server, secret and vault modals have a field"
    return ""

def _modals_problem(modals):
    if type(modals) != "dict" or len(modals) > 32:
        return "modals must be an object of at most 32 modals by id"
    for id, modal in modals.items():
        problem = _modal_problem(modal) if _one_line(id, 64) else "must be an object under a short id"
        if problem:
            return "modals." + id[:64] + ": " + problem
    return ""

_NATIVE_TYPES = ["ai", "terminal", "dashboard"]
_ID_CHARACTERS = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-"

def _types_problem(answer):
    """The registered tab types and the groups that hold every type once."""
    types = answer["tab_types"]
    if type(types) != "list" or len(types) > 128:
        return "tab_types must be a list of at most 128 registrations"
    members = list(_NATIVE_TYPES)
    for row in types:
        if type(row.get("closable", True)) != "bool":
            return "tab type closable must be a boolean"
        id = row.get("id")
        if (not _text(id, 64, 1) or any([c not in _ID_CHARACTERS for c in id.elems()]) or not _text(row.get("group"), 64, 1) or
            not _text(row.get("title"), 128, 1) or id in members[len(_NATIVE_TYPES):]):
            return "tab types need unique identifiers, a title and a group"
        members.append(id)
    for id in members[len(_NATIVE_TYPES):]:
        if id in _NATIVE_TYPES:
            return "tab type conflicts with a native type: " + id
    groups = answer["tab_groups"]
    if type(groups) != "list" or len(groups) > 256 or type(answer["closable"]) != "bool":
        return "return up to 256 tab_groups and a boolean closable for the active tab"
    ids = {}
    for group in groups:
        if not _one_line(group["id"], 64) or group["id"] in ids or type(group["closable"]) != "bool":
            return "tab groups need a unique id and a boolean closable"
        ids[group["id"]] = True
        if type(group["types"]) != "list" or type(group["accepts_from"]) != "list" or len(group["accepts_from"]) > 256:
            return "group types and accepts_from must be lists"
        for member in group["types"]:
            if member not in members:
                return "unknown or repeated tab group member: " + str(member)
            members.remove(member)
    if members:
        return "tab_groups must assign every type, including " + sorted(members)[0]
    for group in groups:
        for source in group["accepts_from"]:
            if source not in ids:
                return "accepts_from names an unknown group: " + str(source)
    return ""

# What the window does with a binding's argument, by command (src/window_app.cpp shortcut); a command that takes none is in
# _PLAIN.
_PLAIN = [
    "open_terminal", "reopen_terminal", "close_terminal", "close_tab", "invoke_service", "clear_composer", "stop",
    "copy_message", "hide_mode", "reload_dashboard", "help", "new_session", "archive_session", "archived_sessions",
]
_ARGUMENTS = {
    "step_session": [-1, 1],
    "move_tab": [-1, 1],
    "output_selection": ["previous", "next", "dismiss", "quote"],
    "find": ["open", "next", "previous", "close"],
    "scroll_transcript": ["top", "bottom", "page_up", "page_down"],
    "select_prompt": ["start", "end"],
    "resolve_limit": ["account", "model"],
    "account_picker": ["open", "previous", "next", "confirm", "cancel"],
    "account_menu": ["account", "select", "login", "logout"],
}
_NAME_CHARACTERS = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"

def _binding_fits(binding):
    command = binding[1]
    if len(binding) == 2:
        return command in _PLAIN
    if len(binding) != 3:
        return False
    argument = binding[2]
    if command in _ARGUMENTS:
        return argument in _ARGUMENTS[command]
    if command in ["select_tab", "zoom"]:
        return _within(argument, (0 if command == "select_tab" else -1024, 1024)) and argument == int(argument)
    if command == "replace_draft":
        return _text(argument, 32768)
    if command == "account_command":
        return _text(argument, 63, 1) and all([c in _NAME_CHARACTERS for c in argument.elems()])
    return command in ["account_action", "open_tab"] and _text(argument, 128, 1)

def _keys_problem(answer):
    bindings = answer["shortcuts"]
    if len(bindings) > 128:
        return "return arrays of up to 128 shortcuts and 6 panels"
    types = {row["id"]: True for row in answer["tab_types"]}
    seen = {}
    for i, binding in enumerate(bindings):
        chord = normal_chord(binding[0])
        if chord == "" or chord in seen or not _binding_fits(binding):
            return "invalid or repeated shortcut at index " + str(i)
        if binding[1] == "open_tab" and binding[2] not in types:
            return "open_tab refers to an unregistered type " + binding[2]
        seen[chord] = True
    repeating = answer["repeating_keys"]
    if type(repeating) != "list" or len(repeating) > 128:
        return "repeating_keys must be a list of at most 128 key chords"
    for i, chord in enumerate(repeating):
        if normal_chord(chord) == "":
            return "repeating_keys entry " + str(i) + " is not a key chord (such as \"Command+ArrowLeft\")"
    passes = answer["session_menu_passes"]
    if type(passes) != "list" or len(passes) > 32:
        return "session_menu_passes must be a list of at most 32 window actions"
    for i, action in enumerate(passes):
        if action != "select_tab" and action not in _PLAIN:
            return "session_menu_passes entry " + str(i) + " is not a window action (such as \"new_session\")"
    return ""

def answer_problem(answer):
    """What is wrong with the rules' answer for one kind of tab (window_rules.star window_answer), "" for nothing."""
    if not _one_line(answer["account_auto_label"], 64):
        return "account_auto_label must be a nonempty display name of up to 64 bytes"
    prompt = answer["prompt_style"]
    if type(prompt) == "dict" and prompt.get("caret_motion", "ease") not in ["ease", "linear"]:
        return "prompt_style.caret_motion must be \"ease\" or \"linear\""
    problem = _surface_problem(answer) or _modals_problem(answer["modals"])
    if problem:
        return problem
    if not _within(answer["terminal_undo_close_seconds"], (0, 86400)):
        return "terminal_undo_close_seconds must be a number of seconds from 0 to 86400"
    kept = answer["terminal_undo_close_kept"]
    if not _within(kept, (0, 1024)) or kept != int(kept):
        return "terminal_undo_close_kept must be a whole number from 0 to 1024"
    if type(answer["centered_account_menu"]) != "bool" or type(answer["sign_in_on_select"]) != "bool":
        return "centered_account_menu and sign_in_on_select must be booleans"
    if not _section_fits(answer["message_card"], _MESSAGE_CARD):
        return _CARD_WORDS
    problem = _transcript_problem(answer["transcript_style"])
    if problem:
        return problem
    if not _within(answer["overlay_opacity"], (0, 1)):
        return "overlay_opacity must be a number from 0 to 1"
    return _types_problem(answer) or _keys_problem(answer)

# ---- What v1 took and put aside -------------------------------------------------------------------------------------------

def _rows_fit(rows, texts, lists):
    """A list of objects, each with these texts and, where it has them, these lists of texts."""
    if type(rows) != "list":
        return False
    for row in rows:
        if type(row) != "dict" or not all([type(row.get(name, "")) == "string" for name in texts]) or "title" not in row:
            return False
        for name in lists:
            if type(row.get(name, [])) != "list" or not all([type(item) == "string" for item in row.get(name, [])]):
                return False
    return True

def _help_field_fits(name, value):
    """Whether /help's sheet can be made and drawn with this field of `help`."""
    if name in ["title", "intro", "close_text", "version_format", "more_title"]:
        return type(value) == "string"
    if name == "dim":
        return _within(value, (0, 1))
    if name == "sections":
        return _rows_fit(value, ["id", "title"], []) and all(["id" in row for row in value])
    if name == "groups":
        return _rows_fit(value, ["title", "section"], ["items"])
    if name == "unlisted":
        return type(value) == "list"
    if name == "colors":
        return type(value) == "dict" and all([_any_colour(v) for v in value.values()])
    if name == "layout":
        return type(value) == "dict" and all([_number(v) for v in value.values()])
    if name == "key_names":
        return type(value) == "dict" and all([type(v) == "string" for v in value.values()])
    return True   # the banner, which is there or not, and what is no field of it

def _put_aside(layer):
    """The values of a layer that v1.0.80's window took and then went on without, one by one, as [path, why]: of the wrong
    kind for what reads them, or, of ui_style, a size it drew and Prax cannot."""
    out = []
    def aside(path):
        out.append([path, _bad(".".join(path))])
    for name, kind in _KINDS.items():
        if name in layer and type(layer[name]) != kind:
            aside([name])
    def inside(name):
        return layer[name] if type(layer.get(name)) == "dict" else {}
    for name in ["tab_labels", "command_help"]:
        for field, text in inside(name).items():
            if type(text) != "string":
                aside([name, field])
    for field, value in inside("help").items():
        if not _help_field_fits(field, value):
            aside(["help", field])
    if not _number(inside("quote_style").get("outline_width", 0)):
        aside(["quote_style", "outline_width"])
    if not _text(inside("clock").get("format", ""), 4096):
        aside(["clock", "format"])
    if layer.get("overlay_opacity") == True and type(layer["overlay_opacity"]) == "bool":
        aside(["overlay_opacity"])
    for field, value in inside("ui_style").items():
        if field in _DRAWN and _within(value, (0, 4096)) and not _within(value, _DRAWN[field]):
            aside(["ui_style", field])
    minutes = layer.get("lock_idle_minutes", LOCK_IDLE_MINUTES)
    if not _within(minutes, _LOCK_MINUTES) or minutes != int(minutes):
        out.append([["lock_idle_minutes"],
                    "lock_idle_minutes must be a whole number of minutes from 1 to 240 (the lock cannot be turned off)"])
    return out

def _without(layer, paths):
    out = dict(layer)
    for path in paths:
        if len(path) == 1:
            out.pop(path[0], None)
        elif path[0] in out:
            out[path[0]] = {k: v for k, v in out[path[0]].items() if k != path[1]}
    return out

# The settings the sizes of the text are made of: each may be in its range and what they come to together not.
_TEXT_SIZES = [
    "body_size", "line_pitch", "title_scale", "heading_scale", "label_size", "small_line_height", "meta_size",
    "meta_line_height", "tool_size", "tool_pitch", "display_line_height", "list_column_em", "quote_line_pitch",
]
# What Prax takes of a text role (app/window_prax/prax_window.cpp).
_ROLE = {"size": (0.01, 1000), "line_height": (0.01, 4000), "weight": (1, 1000), "letter_spacing": (-100, 100)}

def _text_sizes_fit(layer):
    types = dict(kit_theme(layer)["types"], **reply_types(layer))
    if not all([_within(role[name], bounds) for role in types.values() for name, bounds in _ROLE.items()]):
        return False
    ui = client_config(layer)["ui_style"]
    return ui["body_size"] * max(ui["list_column_em"], ui["quote_line_pitch"]) <= 100000

# ---- The calls -------------------------------------------------------------------------------------------------------------

_TABS = [("ai", True), ("dashboard", False), ("terminal", False)]

# How long the window may be left alone before it locks, in minutes, as shipped and at most. v1's nexus_ui took any value
# here and its window then ran with the shipped one; the lock cannot be turned off.
LOCK_IDLE_MINUTES = 10
_LOCK_MINUTES = (1, 240)

def layer_problem(layer):
    """Why v1.0.80's window would refuse the whole layer, "" when it would not. A value the rules themselves fail on fails
    this call, and that is the reason."""
    if "dashboards" in layer:
        # A page's script and style are the client profile's: a layer, however it came to be stored, brings none.
        return "dashboards is locked to the client profile"
    if layer.get("theme_mode", "dark") not in PALETTES:
        return "theme_mode must be dark or high_contrast"
    config = client_config(layer)
    for tab, prompt_open in _TABS:
        problem = answer_problem(window_answer({
            "tab": tab, "type": "", "prompt_open": prompt_open, "has_status": False, "active_tab": 0,
            "account_picker_open": False, "needs_sign_in": False, "tab_count": 1, "group": "", "ui": {}, "sign_in_account": None,
        }, config))
        if problem:
            return problem
    return ""

def _touches(path, key):
    """Whether a change at `key` is one of the value at `path`."""
    name = ".".join(path)
    return key == name or key.startswith(name + ".") or name.startswith(key + ".")

def check_layer(layer, key = "", before = {}):
    """What of a person's layer the window goes by: {"ok": True, "layer", "aside": [why, ...]}, or the reason for none of it.

    With no `key`, for a layer that is there already: a layer v1.0.80 took is taken, and what v1 went on without is put
    aside, value by value. With the `key` of a change, and the layer `before` it: a value there that would be put aside is
    the reason to refuse it, and so are text sizes that came to less before it, whichever setting it changes."""
    if type(layer) != "dict":
        return {"ok": False, "error": "the layer must be an object"}
    aside = _put_aside(layer)
    good = _without(layer, [path for path, _ in aside])
    problem = layer_problem(good)
    if problem:
        return {"ok": False, "error": problem}
    if not _text_sizes_fit(good):
        if key and _text_sizes_fit(_without(before, [path for path, _ in _put_aside(before)])):
            return {"ok": False, "error": _TOGETHER}
        sizes = [["ui_style", field] for field in good.get("ui_style", {}) if field in _TEXT_SIZES]
        aside += [[path, _TOGETHER] for path in sizes]
        good = _without(good, sizes)
    for path, why in aside:
        if key and _touches(path, key):
            return {"ok": False, "error": why}
    return {"ok": True, "layer": good, "aside": [why for _, why in aside]}

def check_locked(key):
    return locked_rule(key)

# The settings nothing in v2's window reads yet, by the piece of the window port that brings what reads them. They can be
# shown and unset, and a layer that has them is good; set refuses them, so that no one is told a change is live that is
# not. app_window_settings_test fails when one of these does something, and when any other does nothing.
NOT_YET = {
    "the composer (piece W3)": [
        "prompt_selection_shortcuts", "prompt_style.bold", "prompt_style.caret_curve",
        "prompt_style.caret_fall_ratio", "prompt_style.caret_gap", "prompt_style.caret_hold",
        "prompt_style.caret_motion", "prompt_style.caret_peak", "prompt_style.caret_seconds", "prompt_style.gap",
        "prompt_style.max_lines", "prompt_style.radius", "prompt_style.text_peak", "ui_flags.paste_as_quote",
        "ui_flags.paste_link_plain", "ui_flags.prompt_history_repeat", "ui_keys.cut", "ui_keys.history_next",
        "ui_keys.history_previous", "ui_keys.paste", "ui_keys.remove_attachment", "ui_style.action_width",
        "ui_style.attachment_stamp_size", "ui_style.attachment_stamp_stack", "ui_style.bold_weight",
        "ui_style.caret_floor", "ui_style.focused_outline_inset", "ui_style.focused_outline_width",
        "ui_style.insertion_caret_min_width", "ui_style.insertion_caret_width", "ui_style.pending_dash_gap",
        "ui_style.pending_dash_length", "ui_style.selection_opacity", "ui_style.selection_pulse_amplitude",
        "ui_text.attachment_failed", "ui_text.attachment_more", "ui_text.clipboard_empty",
        "ui_text.clipboard_failed", "ui_text.clipboard_file_failed", "ui_text.clipboard_image_failed",
        "ui_text.clipboard_size", "ui_text.cut_prompt", "ui_text.prompt_failure", "ui_text.prompt_limit",
    ],
    "the knight rider bar, which stands with the composer (W4, W3)": [
        "ui_style.cursor_busy_dim_chroma", "ui_style.cursor_busy_dim_hue", "ui_style.cursor_busy_dim_lightness",
        "ui_style.cursor_idle_chroma", "ui_style.cursor_idle_hue", "ui_style.cursor_idle_lightness",
        "ui_style.cursor_lost_chroma", "ui_style.cursor_lost_hue", "ui_style.cursor_lost_lightness",
        "ui_style.cursor_working_chroma", "ui_style.cursor_working_hue", "ui_style.cursor_working_lightness",
    ],
    "the account menu, the pickers and their cards (W6, W7)": [
        "account_auto_label", "centered_account_menu", "ui_style.account_anchor_extra_height",
        "ui_style.account_chevron_scale",
        "account_menu.dialog_text_em", "account_picker_keys", "account_picker_shortcuts",
        "account_shortcuts", "account_switch_keys", "limit_choice_keys", "message_card.email_ink",
        "message_card.row_gap", "message_card.row_height", "message_card.selected_fill",
        "message_card.selected_ink", "message_card.selected_opacity", "message_card.selected_radius",
        "message_card.side_extension", "message_card.unselected_weight", "message_card.vertical_extension",
        "message_card.visible_rows", "modals.logout", "modals.server", "modals.vault", "sign_in_on_select",
        "ui_flags.archive_clean_session_without_asking", "ui_flags.selector_wrap",
       
        "ui_style.account_row_extra_height", "ui_style.dialog_inset", "ui_style.selector_padding_lines",
        "ui_text.account_switch_pending", "ui_text.account_title", "ui_text.cancel", "ui_text.change_server",
        "ui_text.connect_choose_account", "ui_text.connect_sign_out", "ui_text.effort_item",
        "ui_text.effort_item_unknown", "ui_text.enable_sign_out", "ui_text.hide_mode_item", "ui_text.load_empty",
        "ui_text.load_title", "ui_text.logout_failed", "ui_text.model_item", "ui_text.model_item_unknown",
        "ui_text.no_linked_accounts", "ui_text.no_signed_in_account", "ui_text.open_ai_account",
        "ui_text.select_usage", "ui_text.server_description", "ui_text.server_placeholder",
        "ui_text.sign_in_another", "ui_text.sign_out_title",
    ],
    "sign-in and the vault (W7, D5)": [
        "ui_text.secrets_needs_account", "ui_text.secrets_usage", "ui_text.sign_in_action",
        "ui_text.sign_in_bad_address", "ui_text.sign_in_callback_gone", "ui_text.sign_in_code_name",
        "ui_text.sign_in_hint", "ui_text.sign_in_locked", "ui_text.sign_in_opening", "ui_text.sign_in_other_tab",
        "ui_text.sign_in_other_window", "ui_text.sign_in_server_machine", "ui_text.sign_in_title",
        "ui_text.vault_empty", "ui_text.vault_enter_value", "ui_text.vault_failed", "ui_text.vault_save_failed",
        "ui_text.vault_title", "ui_text.vault_unavailable",
    ],
    "the overlay, notifications and quitting (P3)": [
        "notification_quiet_ais", "overlay_opacity", "ui_flags.notification_sound",
        "ui_flags.notification_when_active", "ui_flags.notifications", "ui_flags.overlay_blur",
        "ui_style.notification_interval_seconds", "ui_text.notification_failed_body",
        "ui_text.notification_failed_title", "ui_text.notification_finished_body",
        "ui_text.notification_finished_title", "ui_text.notification_question_body",
        "ui_text.notification_question_title", "ui_text.quit_unsupported", "ui_text.restart_unsupported",
    ],
    "the transcript's goal, flash and offline state (W1b)": [
        "output_selection_keys", "ui_colors.connecting_ink", "ui_style.connecting_text_size",
        "ui_text.close_needs_ai", "ui_text.connecting_label", "ui_text.help_failed",
        "ui_text.help_missing", "ui_text.image_copy_failed", "ui_text.session_new_prompt",
        "ui_text.stop_needs_ai",
    ],
    "dashboards (W9)": [
       
        "ui_text.dashboard_unavailable",
    ],
    "terminals and registered tabs (W10)": [
        "tab_types", "terminal_undo_close_kept", "terminal_undo_close_seconds", "ui_style.terminal_size",
        "ui_text.renderer_unavailable", "ui_text.service_required",
    ],
    "the window's size, its text scale, its light on a display with headroom and its recorder (P1)": [
        "ui_flags.performance_recording", "ui_style.default_zoom_desktop", "ui_style.highlight_hdr_flash",
        "ui_style.highlight_hdr_floor", "ui_style.highlight_hdr_pulse", "ui_style.sessions_kept_per_tab",
        "ui_style.window_height", "ui_style.window_width", "ui_style.zoom_max",
    ],
    "phones and tablets, which v2 has no window for (roadmap row 4.20), and the lock's time, which v1 read on a phone alone": [
        "lock_idle_minutes", "phone", "ui_flags.mobile_full_width_replies", "ui_flags.mobile_tap_ends_editing",
        "ui_flags.mobile_top_dialogs", "ui_style.default_zoom_mobile", "ui_style.image_long_press_ms",
        "ui_style.phone_back_edge", "ui_style.phone_back_size", "ui_style.phone_bar_top",
        "ui_style.phone_menu_gap", "ui_style.phone_menu_row_height", "ui_style.phone_menu_side",
        "ui_style.phone_menu_vertical", "ui_style.phone_talk_bottom", "ui_style.tablet_edge",
        "ui_text.lock_again_tap", "ui_text.lock_method_ios_face_id", "ui_text.lock_method_ios_passcode",
        "ui_text.lock_method_ios_touch_id", "ui_text.lock_retry_tap",
    ],
}

def window_applies(key, value = None):
    """Whether a value set at `key` changes the window."""
    if key == "window_keys" or key.startswith("window_keys."):
        # A chord of an action no press runs yet, by the action; one that is on it as shipped is no change.
        bound = value if type(value) == "dict" else {key[len("window_keys."):]: value}
        for chord, action in bound.items():
            if type(action) == "string" and not window_action_acts(action) and WINDOW_KEYS.get(chord) != action:
                return {"applies": False, "error": "v2's window does not apply window_keys " + action + " yet."}
    for names in NOT_YET.values():
        for name in names:
            inside, rest = value, name[len(key) + 1:]
            under = key == name or key.startswith(name + ".")
            if not under and name.startswith(key + "."):
                # A whole section given at once, with the setting in it.
                for part in rest.split("."):
                    inside = inside.get(part) if type(inside) == "dict" else None
                under = inside != None
            if under:
                return {"applies": False, "error": "v2's window does not apply " + name + " yet."}
    return {"applies": True}

def range_ends():
    """Every end of a range above, as [key, value]: app_window_prax_settings_test draws the ones that may be set."""
    out = []
    for section, fields in [
        ("message_card", _MESSAGE_CARD), ("transcript_style", _TRANSCRIPT_STYLE), ("tab_style", _TAB_STYLE), ("prompt_style", _PROMPT_STYLE),
        ("account_menu", _ACCOUNT_MENU), ("ui_style", dict(_UI_STYLE, **_DRAWN)),
    ]:
        for name, want in fields.items():
            if type(want) == "tuple":
                out += [[section + "." + name, want[0]], [section + "." + name, want[1]]]
    return out

def settings_shown(layer):
    """What nexus_ui's show answers from: the shipped settings, and those with the person's layer over them."""
    shipped = client_config({})
    effective = client_config(layer)
    if layer.get("theme_mode") in PALETTES:
        # The palette's own colours, where the layer names none.
        palette = PALETTES[layer["theme_mode"]]
        inks = dict(effective["ui_colors"], background = palette["bg0"], control_ink = palette["text1"])
        effective["ui_colors"] = dict(inks, **layer.get("ui_colors", {}))
    return {"shipped": shipped, "effective": effective}
