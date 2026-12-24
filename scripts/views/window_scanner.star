"""The knight rider bar and the state cursor (v1.0.80 src/view.cpp, the strip; roadmap rows 4.6 and 4.11).

scanner(state, layer, room) is the node (app/window_prax/elements/scanner.h) for the selected session's cursor, in a row
`room` px wide; the view that holds the transcript puts it under the last text. look_color(look, layer) is the one colour
a light with no strip has, the session menu's. Nothing here moves: the engine draws the sweep from these numbers, so an
edit of one, here or in the layer, is on the next frame.
"""

load("scripts/views/theme.star", "V1_LAYER_DEFAULTS", "resolve_theme")

# v1.0.80's shipped values (policy/rules/config.json, and src/window_app.h for those it leaves out), by the settings a
# layer changes them with.
V1_TRANSCRIPT_STYLE = {
    "scanner_curve": [[0, 0], [0.5, 1], [1, 0]],    # the head's place over one sweep: out and back
    "scanner_motion": "ease",                       # or "linear"
    "scanner_seconds": 1.5,
    "scanner_gap": 4.2,
    "scanner_peak": 3,
    "scanner_count_hold": 0.25,                     # a change of the agents shows once it has held this long
    "scanner_pause": 0.1,
    "scanner_ease": 0.033333333,
    "scanner_fade": 0.17,
    "scanner_pulse_floor": 0.12,
    "scanner_nudge_peak": 1,
    "scanner_nudge_seconds": 0.3,
    "scanner_nudge_dark_seconds": 0.055,
    "idle_animations": True,
    "battery_animation_idle_seconds": 0,
    "fill": "#252525",
    "radius": 25.2,
    "caption_padding_x": 14.98,
    "caption_padding_y": 8.4,
    "status_ink": "#d8d8d8",
}
V1_UI_STYLE = {
    "scanner_share_percent": 66.666667,             # of the row: the width of an AI's text
    "person_bubble_max_percent": 50,
    "scanner_spread": 0.55,
    "scanner_decay_seconds": 0.35,
    "scanner_core": 0.7,
    "scanner_dim_gain": 0.09,
    "scanner_glow_radius": 9,
    "scanner_glow_strength": 0.75,
    "cursor_glow_radius": 6,
    "cursor_glow_strength": 0.5,
    "cursor_down_lightness": 0.62,
    "cursor_down_chroma": 0.21,
    "cursor_down_hue": 27,
}

# The stroke of the hollow cell, "nexus does not know right now", and what stands before the badge's number.
LOST_OUTLINE_WIDTH = 1.5
BADGE_PREFIX = "+"

def _section(layer, name, defaults):
    out = dict(defaults)
    value = layer.get(name) if type(layer) == "dict" else None
    if type(value) == "dict":
        out.update(value)
    return out

def _tabs(layer):
    resolved = resolve_theme(layer if type(layer) == "dict" else {})
    if not resolved["ok"]:
        fail("the settings layer does not resolve: " + resolved["error"])
    return resolved["theme"]["tab_style"]

def _on(layer, transcript):
    return transcript.get("scanner_ink") or _tabs(layer)["selected_fill"]

def _broken(ui):
    return {"l": ui["cursor_down_lightness"], "c": ui["cursor_down_chroma"], "h": ui["cursor_down_hue"]}

def look_color(look, layer = {}):
    """A light's colour by its session's look: {"ink": color}, or {"oklch": {"l", "c", "h"}} for a broken one."""
    if look == "pulse":
        return {"ink": _on(layer, _section(layer, "transcript_style", V1_TRANSCRIPT_STYLE))}
    if look == "red":
        return {"oklch": _broken(_section(layer, "ui_style", V1_UI_STYLE))}
    return {"ink": _tabs(layer)["ink"]}

def scanner(state, layer, room):
    """The bar for state["cursor"], or None when no session is selected."""
    cursor = state.get("cursor", {})
    if "session" not in cursor:
        return None
    transcript = _section(layer, "transcript_style", V1_TRANSCRIPT_STYLE)
    ui = _section(layer, "ui_style", V1_UI_STYLE)
    prompt = _section(layer, "prompt_style", V1_LAYER_DEFAULTS["prompt_style"])
    height = prompt["caret_height"]
    return {
        "kind": "scanner",
        "key": "scanner",
        "session": cursor["session"],
        "look": cursor["look"],
        "agents": cursor["agents"],
        "nudges": cursor["nudges"],
        "others": cursor.get("others", []),
        "still": transcript["idle_animations"] != True,
        "battery_idle_seconds": transcript["battery_animation_idle_seconds"],
        "room": room,
        "share_percent": ui["scanner_share_percent"],
        "person_max_percent": ui["person_bubble_max_percent"],
        # A lamp is the prompt's caret: the same cell, in the scanner's light.
        "cell_width": height * prompt["caret_aspect"],
        "cell_height": height,
        "radius": prompt["caret_radius"],
        "gap": transcript["scanner_gap"],
        "outline_width": LOST_OUTLINE_WIDTH,
        "off": prompt["fill"],
        "on": _on(layer, transcript),
        "broken": _broken(ui),
        "core": ui["scanner_core"],
        "dim": ui["scanner_dim_gain"],
        "peak": transcript["scanner_peak"],
        "glow_radius": ui["scanner_glow_radius"],
        "glow_strength": ui["scanner_glow_strength"],
        "rest_glow_radius": ui["cursor_glow_radius"],
        "rest_glow_strength": ui["cursor_glow_strength"],
        "curve": transcript["scanner_curve"],
        "motion": transcript["scanner_motion"],
        "seconds": transcript["scanner_seconds"],
        "spread": ui["scanner_spread"],
        "decay": ui["scanner_decay_seconds"],
        "count_hold": transcript["scanner_count_hold"],
        "pause": transcript["scanner_pause"],
        "ease": transcript["scanner_ease"],
        "fade": transcript["scanner_fade"],
        "pulse_floor": transcript["scanner_pulse_floor"],
        "nudge_peak": transcript["scanner_nudge_peak"],
        "nudge_seconds": transcript["scanner_nudge_seconds"],
        "nudge_dark_seconds": transcript["scanner_nudge_dark_seconds"],
        "badge": {
            "prefix": BADGE_PREFIX,
            "role": "meta",
            "ink": transcript["status_ink"],
            "preserve": True,
            "fill": transcript["fill"],
            "radius": transcript["radius"],
            "padding_x": transcript["caption_padding_x"],
            "padding_y": transcript["caption_padding_y"],
        },
        "self": "start",
    }

_TEST_STATE = {"cursor": {"session": "7", "look": "pulse", "agents": 3, "nudges": 0, "others": []}}

def test_scanner_is_v1s():
    node = scanner(_TEST_STATE, {}, 900)
    if node["on"] != "#86c5ff" or node["off"] != "#272728" or node["room"] != 900:
        fail("the bar's colours are the selected tab's blue over the prompt's grey")
    if scanner({"cursor": {"others": []}}, {}, 900) != None or scanner({}, {}, 900) != None:
        fail("no session, no bar")

def test_scanner_follows_the_layer():
    layer = {
        "transcript_style": {"scanner_ink": "#ff0000", "scanner_motion": "linear", "idle_animations": False},
        "ui_style": {"scanner_spread": 1},
        "prompt_style": {"caret_height": 20, "caret_aspect": 0.5},
    }
    node = scanner(_TEST_STATE, layer, 900)
    if node["on"] != "#ff0000" or node["motion"] != "linear" or not node["still"] or node["spread"] != 1:
        fail("the layer's scanner settings are the bar's")
    if node["cell_width"] != 10 or node["decay"] != 0.35:
        fail("a lamp is the prompt's caret, and what the layer leaves out stays")
    if look_color("pulse", layer) != {"ink": "#ff0000"} or look_color("grey") != {"ink": "#999999"}:
        fail("a light has the bar's colour at work and the tabs' ink at rest")
