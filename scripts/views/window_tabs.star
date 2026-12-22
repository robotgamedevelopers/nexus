"""The window's tab strip, for the Prax window (app/window_prax).

The game's half of the window: what the strip shows, in what order, in which words, and every size and colour it is
drawn with. The engine (app/window_prax/prax_window.cpp) only declares what this returns through Prax's kit, one kit
call per node, and draws it; it holds no word, colour, size or choice of its own.

v1.0.80 is the specification: the strip is src/view.cpp's strip() and its theme is windowTheme() (src/view.cpp). Every
value comes from the settings layer over theme.star's defaults (resolve_theme), so a change to the layer, or to this
file or theme.star, is drawn on the next frame with no restart (docs/ui-customization.md).
"""

load("scripts/views/theme.star", "resolve_theme")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# v1 sets a tab's title in the kit's MonoNum role at tab_style.weight, and the selected tab's in MonoStrong at
# tab_style.selected_weight (src/view.cpp kTabRole, kSelectedTabRole and windowTheme): two roles, so the two weights can
# differ. Both are the ui family (mono false), at the body size and line pitch.
TAB_ROLE = "mono_num"
SELECTED_TAB_ROLE = "mono_strong"

# The palette slots of Prax's kit (pr/kit_theme.h PrKitPalette). theme.star's palettes carry more colours than the kit
# has slots (the cursor's, the credits'); only these go to the kit.
KIT_PALETTE_SLOTS = [
    "accent", "accentWeak", "textSelection", "accentText", "accentHover", "accentPress", "success", "warning", "danger",
    "bg0", "bg1", "bg2", "bg3", "bg4", "bgViewport", "line1", "line2", "line3",
    "text1", "text2", "text3", "text4", "textInverse", "hudFill", "hudBorder", "axisX", "axisY", "axisZ", "axisW",
]

# The line under a script that failed to compile, over the last good view (the engine's words until now:
# app/engine/engine.cpp "script error: ... - showing the last good version").
SCRIPT_ERROR_PREFIX = "script error: "
SCRIPT_ERROR_SUFFIX = " - showing the last good version"

def _theme(layer):
    """The resolved theme of the settings layer; theme.star's defaults when the layer does not resolve."""
    resolved = resolve_theme(layer if type(layer) == "dict" else {})
    if not resolved["ok"]:
        resolved = resolve_theme({})
    return resolved["theme"]

def _hex_byte(n):
    digits = "0123456789abcdef"
    n = max(0, min(255, int(n)))
    return digits[n // 16] + digits[n % 16]

def _with_opacity(color, opacity):
    """#rrggbb at `opacity` as #rrggbbaa, as v1's faded() and highlight() give a colour its alpha."""
    if len(color) == 9:
        color = color[:7]
    return color + _hex_byte(opacity * 255 + 0.5)

def kit_theme(layer = {}):
    """The kit's theme, as v1's windowTheme makes it from the settings: its palette slots and its text roles."""
    theme = _theme(layer)
    tabs = theme["tab_style"]
    type_scale = theme["typography"]
    colors = theme["ui_colors"]
    palette = {}
    for slot in KIT_PALETTE_SLOTS:
        value = theme["palette"].get(slot)
        if value != None:
            palette[slot] = value
    palette["bg0"] = colors.get("background", palette.get("bg0"))
    palette["bg1"] = _with_opacity(tabs["fill"], tabs.get("opacity", 1.0))
    if "control_hover" in colors:
        palette["bg2"] = colors["control_hover"]
    if "control_divider" in colors:
        palette["line2"] = colors["control_divider"]
    palette["text1"] = colors.get("control_ink", palette.get("text1"))
    size = type_scale["body_size"]
    pitch = type_scale["line_pitch"]
    normal = type_scale.get("normal_weight", 400)
    return {
        "variant": "light" if theme["theme_mode"] == "light" else "dark",
        "palette": palette,
        "types": {
            "body": {"size": size, "line_height": pitch, "weight": normal},
            TAB_ROLE: {"size": size, "line_height": pitch, "weight": tabs["weight"], "mono": False},
            SELECTED_TAB_ROLE: {"size": size, "line_height": pitch, "weight": tabs["selected_weight"], "mono": False},
        },
    }

def tab_title(ai):
    """A tab's text: the AI's name alone, whatever its sessions (v1: src/view.cpp strip, "Always, only the AI name")."""
    return ai["name"]

def _tab(ai, index, selected, tabs):
    tab = {
        "id": ai["name"],
        "selected": selected,
        "height": min(tabs["tab_height"], tabs["height"]),
        "align": "center",
        "margin_left": tabs["leading"] if index == 0 else tabs["gap"],
        "label": {
            "text": tab_title(ai),
            "role": SELECTED_TAB_ROLE if selected else TAB_ROLE,
            "ink": tabs["selected_ink"] if selected else tabs["ink"],
        },
    }
    if selected:
        # The selected tab is a filled, rounded pill with no accent rule under it (src/view.cpp strip).
        tab["background"] = _with_opacity(tabs["selected_fill"], tabs["selected_opacity"])
        tab["radius"] = tabs["selected_radius"]
        tab["bottom_rule"] = False
    return tab

def tab_view(state, layer = {}, error = ""):
    """The window: the AI tabs of `state` ({"ais": [{"name", "session"}], "selected": name}) in their order.

    `error` is a script that did not compile: the last good view is drawn with one line saying so.
    """
    theme = _theme(layer)
    tabs = theme["tab_style"]
    selected = state.get("selected", "")
    ais = state.get("ais", [])
    strip = {
        "kind": "tab_strip",
        "key": "ai_tabs",
        "height": tabs["height"] + theme["strip_border_height"],
        "grow": True,
        "tabs": [_tab(ai, i, ai["name"] == selected, tabs) for i, ai in enumerate(ais)],
    }
    children = [{"kind": "row", "key": "header", "children": [strip]}]
    if error:
        first = error.split("\n")[0]
        children.append({
            "kind": "label",
            "key": "script_error",
            "text": SCRIPT_ERROR_PREFIX + first + SCRIPT_ERROR_SUFFIX,
            "role": "body",
            "ink": theme["palette"]["danger"],
        })
    return {"kind": "panel", "key": "window", "background": "app", "children": children}

def test_tab_view_selects_and_orders():
    view = tab_view({"ais": [{"name": "ada", "session": 2}, {"name": "bo", "session": 3}], "selected": "bo"})
    strip = view["children"][0]["children"][0]
    if [t["id"] for t in strip["tabs"]] != ["ada", "bo"]:
        fail("tabs out of order")
    if strip["tabs"][0]["selected"] or not strip["tabs"][1]["selected"]:
        fail("wrong tab selected")
    if "background" in strip["tabs"][0] or "background" not in strip["tabs"][1]:
        fail("only the selected tab is filled")
