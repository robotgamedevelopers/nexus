"""The person's text scale (Command-plus and Command-minus) over the whole window, at one place.

window.star gives every part the settings as they are at that scale: each length v1.0.80 multiplies by its text scale is
already multiplied (src/view.cpp k()), so a part reads its sizes from client_config(layer) and knows nothing of the scale. The
lengths v1 leaves as they are are left: the hairlines (the borders of the prompt, the panel and the strip, the line under it),
the menus' rows and corners (account_menu), and every width that is a share of the window.

A part with a length that is no setting multiplies it by ui_style's "text_scale", which only this module sets.
"""

load("scripts/views/theme.star", "FIXED_CHROME")
load("scripts/views/window_config.star", "client_config", "text_scale")
load("scripts/views/window_help.star", "help_config")
load("scripts/views/window_reply.star", "PROMPT_PADDING_X")
load("scripts/views/window_scanner.star", "V1_TRANSCRIPT_STYLE")
load("scripts/views/window_transcript.star", "PROMPT_HEIGHT")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# The settings that are lengths of the text's own. One no shipped setting names has its default from the part that keeps it.
SCALED = {
    "ui_style": {name: None for name in [
        "body_size", "label_size", "meta_size", "terminal_size", "connecting_text_size", "line_pitch", "tool_size", "tool_pitch",
        "entry_gap", "bubble_padding_x", "bubble_padding_y", "column_inset", "cursor_gap", "footer_padding", "attachment_stamp_size",
        "insertion_caret_width", "focused_outline_width", "focused_outline_inset", "credits_outline_width",
        "table_corner_radius", "table_highlight_radius", "table_highlight_padding", "scanner_glow_radius", "cursor_glow_radius",
        "account_anchor_extra_height", "account_row_extra_height", "dialog_margin", "dialog_inset",
        "clock_size", "clock_margin_left", "clock_margin_right", "clock_offset_y", "notch_margin", "notch_min_lane_width",
    ]},
    "tab_style": {"height": None, "tab_height": None, "selected_radius": None, "gap": FIXED_CHROME["tab_style"]["gap"],
                  "leading": FIXED_CHROME["tab_style"]["leading"]},
    "transcript_style": {
        "radius": None, "caption_padding_x": None, "caption_padding_y": None, "tool_gap": None, "tool_chevron_size": None,
        "tool_chevron_gap": None, "code_padding": None, "code_radius": None, "code_size_offset": None,
        "sent_outline_width": None, "pending_outline_width": None, "modal_outline_width": None,
        "goal_padding": None, "goal_outline_width": None, "scanner_gap": V1_TRANSCRIPT_STYLE["scanner_gap"],
    },
    "prompt_style": {
        "padding_x": PROMPT_PADDING_X, "height": PROMPT_HEIGHT, "radius": None, "caret_height": None, "caret_radius": None, "caret_gap": None,
        "caret_offset_y": None,
    },
    "message_card": {"radius": None, "selected_radius": None, "text_size": None},
    "quote_style": {"outline_width": None},
}

# The sizes of the help sheet's type; its other lengths are in ems of it (window_help.star).
HELP_SIZES = ["title_size", "intro_size", "section_size", "heading_size", "key_size", "text_size"]

def _is_number(value):
    return type(value) in ["int", "float"]

def _help(config, window, k):
    """The help sheet's settings at the scale `k`. Its type is fitted to the window first, and shrinks to show the whole sheet
    down to min_scale of the size it has in the settings, however large the scale (v1.0.80: src/view.cpp planHelpSheet)."""
    help = config.get("help", {})
    layout = help_config(config, window.get("platform", "macos"))["layout"]
    width, height = window.get("width", 0), window.get("height", 0)
    if width <= 0 or height <= 0 or not all([_is_number(layout[n]) for n in HELP_SIZES + ["reference_width", "reference_height", "min_scale", "max_scale"]]):
        return help   # and the sheet says what is wrong with it
    fit = min(width / layout["reference_width"], height / layout["reference_height"])
    fit = max(layout["min_scale"], min(fit, layout["max_scale"]))
    if min(width, height) / fit < 200:
        return help   # a window too small to be its own reference (help_sheet.cpp): the sheet is as at the scale 1
    # The same fit from the scaled sizes: the window is its own reference, and the least it shrinks to is divided by k.
    layout.update({name: layout[name] * k for name in HELP_SIZES})
    layout.update({"reference_width": width / fit, "reference_height": height / fit, "min_scale": max(0.25, min(layout["min_scale"] / k, fit))})
    return dict(help, layout = layout)

def at_text_scale(state, layer = {}):
    """`layer` with every scaled length as it is at the person's text scale; `layer` itself at the scale 1."""
    config = client_config(layer)
    k = text_scale(state, config)
    if k == 1:
        return layer
    out = dict(layer if type(layer) == "dict" else {})
    for section, lengths in SCALED.items():
        shipped = config.get(section, {})
        scaled = dict(out.get(section, {}))
        for name, default in lengths.items():
            length = shipped.get(name, default)
            if _is_number(length):   # what is none is left for the part that reads it to refuse
                scaled[name] = length * k
        out[section] = scaled
    # The strip's own limits (theme.star): a zoom past them leaves the tabs as tall as they go.
    tabs = out["tab_style"]
    if _is_number(tabs.get("height")) and _is_number(tabs.get("tab_height")):
        tabs["height"] = max(12, min(tabs["height"], 256))
        tabs["tab_height"] = max(10, min(tabs["tab_height"], tabs["height"]))
    out["ui_style"]["text_scale"] = k
    out["help"] = _help(config, state.get("window", {}), k)
    return out

def _test_state(steps):
    return {"window": {"width": 1000, "height": 780, "platform": "linux"}, "text": {"steps": steps}}

_TEST_LAYER = {
    "ui_style": {"zoom_step": 0.5, "zoom_min": 0.5, "zoom_max": 8, "default_zoom_desktop": 1, "body_size": 20, "prompt_border_width": 1},
    "tab_style": {"height": 50, "tab_height": 40},
    "help": {"layout": {"min_scale": 0.8, "text_size": 20}},
}

def test_every_length_has_a_value():
    config = client_config({})
    for section, lengths in SCALED.items():
        missing = [name for name, default in lengths.items() if config.get(section, {}).get(name, default) == None]
        if missing:
            fail(section + " has no " + ", ".join(missing) + ": it would stay as it is at every scale")

def test_only_the_texts_lengths_are_scaled():
    if at_text_scale(_test_state(0), _TEST_LAYER) != _TEST_LAYER:
        fail("at the scale 1 the settings are as they are")
    large = client_config(at_text_scale(_test_state(1), _TEST_LAYER))
    if [large["ui_style"][n] for n in ["body_size", "prompt_border_width", "text_scale"]] != [30, 1, 1.5]:
        fail("the text is larger and its hairlines are not")
    if [large["tab_style"]["height"], large["tab_style"]["tab_height"], large["prompt_style"]["padding_x"]] != [75, 60, PROMPT_PADDING_X * 1.5]:
        fail("and so are the tabs, and a length only the code has")
    if large["account_menu"] != client_config(_TEST_LAYER)["account_menu"]:
        fail("a menu's rows are not")

def test_a_setting_that_is_no_length_stops_nothing():
    odd = dict(_TEST_LAYER, ui_style = dict(_TEST_LAYER["ui_style"], terminal_size = "large", dialog_inset = None),
               help = {"layout": {"text_size": "x"}})
    ui = at_text_scale(_test_state(1), odd)["ui_style"]
    if ui["terminal_size"] != "large" or ui["body_size"] != 30:
        fail("it is left as it is, and the rest is scaled")

def test_the_ends_of_the_scale():
    for steps in [14, -1]:
        tabs = at_text_scale(_test_state(steps), dict(_TEST_LAYER, tab_style = {"height": 50, "tab_height": 14}))["tab_style"]
        if tabs["height"] > 256 or tabs["tab_height"] < 10 or tabs["tab_height"] > tabs["height"]:
            fail("tabs the strip takes: " + str(tabs))

def test_the_help_sheet_is_fitted_first():
    layout = at_text_scale(_test_state(1), _TEST_LAYER)["help"]["layout"]
    fit = min(1000 / layout["reference_width"], 780 / layout["reference_height"])
    if abs(fit - 0.8) > 0.0001 or layout["text_size"] != 30 or abs(layout["min_scale"] - 0.8 / 1.5) > 0.0001:
        fail("fitted as at the scale 1, larger by it, and shrinking to the same least: " + str(layout))
