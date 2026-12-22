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

# What a tab that is not an AI's is called, by kind, unless the layer's tab_labels says otherwise (v1:
# policy/rules/config.json tab_labels, window.star _titles).
DEFAULT_TAB_LABELS = {"sprint": "Dashboard"}

# The window's tab kinds as v1's labels know them: the dashboard tab is v1's "sprint".
_LABEL_KIND = {"dashboard": "sprint"}

def tab_title(tab, layer = {}):
    """A tab's text: an AI's name alone with its first letter capital, whatever its sessions; another tab's label
    (v1: window.star _titles, src/view.cpp strip "Always, only the AI name")."""
    if tab.get("kind", "ai") == "ai":
        name = tab.get("ai", "")
        return name[:1].upper() + name[1:]
    labels = dict(DEFAULT_TAB_LABELS)
    if type(layer) == "dict" and type(layer.get("tab_labels")) == "dict":
        labels.update(layer["tab_labels"])
    kind = _LABEL_KIND.get(tab.get("kind"), tab.get("kind"))
    return labels.get(kind, tab.get("title", ""))

def _tab(tab, index, selected, tabs, layer):
    result = {
        "id": tab["id"],
        "selected": selected,
        "height": min(tabs["tab_height"], tabs["height"]),
        "align": "center",
        "margin_left": tabs["leading"] if index == 0 else tabs["gap"],
        "label": {
            "text": tab_title(tab, layer),
            "role": SELECTED_TAB_ROLE if selected else TAB_ROLE,
            "ink": tabs["selected_ink"] if selected else tabs["ink"],
        },
    }
    if selected:
        # The selected tab is a filled, rounded pill with no accent rule under it (src/view.cpp strip).
        result["background"] = _with_opacity(tabs["selected_fill"], tabs["selected_opacity"])
        result["radius"] = tabs["selected_radius"]
        result["bottom_rule"] = False
    return result

def tab_view(state, layer = {}, error = ""):
    """The window's header: its tabs (`state`, the window's own: {"tabs": [{"id", "kind", "ai", "title"}],
    "selected": id}) in the strip's order.

    `error` is a script that did not compile: the last good view is drawn with one line saying so.
    """
    theme = _theme(layer)
    tabs = theme["tab_style"]
    selected = state.get("selected", "")
    shown = state.get("tabs", [])
    strip = {
        "kind": "tab_strip",
        "key": "ai_tabs",
        "height": tabs["height"] + theme["strip_border_height"],
        "grow": True,
        "tabs": [_tab(tab, i, tab["id"] == selected, tabs, layer) for i, tab in enumerate(shown)],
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
    view = tab_view({"tabs": [{"id": "2", "kind": "ai", "ai": "ada"}, {"id": "3", "kind": "ai", "ai": "bo"},
                              {"id": "1", "kind": "dashboard", "title": "sprint"}], "selected": "3"})
    strip = view["children"][0]["children"][0]
    if [t["id"] for t in strip["tabs"]] != ["2", "3", "1"]:
        fail("tabs out of order")
    if strip["tabs"][0]["selected"] or not strip["tabs"][1]["selected"]:
        fail("wrong tab selected")
    if "background" in strip["tabs"][0] or "background" not in strip["tabs"][1]:
        fail("only the selected tab is filled")
    if [t["label"]["text"] for t in strip["tabs"]] != ["Ada", "Bo", "Dashboard"]:
        fail("titles are not v1's")
