"""The window's tab strip, for the Prax window (app/window_prax).

The game's half of the window: what the strip shows, in what order, in which words, and every size, colour and choice it
is drawn with, down to the kit's control size, the label's wrap and the root's overflow. The engine
(app/window_prax/elements/) only declares what this returns through Prax's kit, one kit call per node; it holds no word,
colour, size or choice of its own, and refuses a value it does not know.

v1.0.80 is the specification: the strip is src/view.cpp's strip() and its theme is windowTheme() (src/view.cpp), with
the values of policy/rules/config.json. Every value comes from the settings layer over the defaults here and in
theme.star (resolve_theme), so a change to the layer, or to this file or theme.star, is drawn on the next frame with no
restart (docs/ui-customization.md).
"""

load("scripts/views/theme.star", "resolve_theme")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# v1 sets a tab's title in the kit's MonoNum role at tab_style.weight, and the selected tab's in MonoStrong at
# tab_style.selected_weight (src/view.cpp kTabRole, kSelectedTabRole and windowTheme): two roles, so the two weights can
# differ. Both are the ui family (mono false), at the body size and line pitch.
TAB_ROLE = "mono_num"
SELECTED_TAB_ROLE = "mono_strong"

# v1.0.80's defaults (policy/rules/config.json and src/window_app.h) for the values the strip and its theme read that
# theme.star does not carry. A layer's ui_style, transcript_style, ui_colors, ui_fonts and reorder_tabs override them.
V1_UI_STYLE = {
    "body_size": 28,
    "line_pitch": 39.76,
    "normal_weight": 400,
    "letter_spacing": 0,
    "label_size": 24,
    "small_line_height": 1.2,
    "display_line_height": 1.42,
    "highlight_sdr_pulse": 0.1,
    "highlight_sdr_flash": 0.19,
}
V1_TRANSCRIPT_STYLE = {
    "highlight_energy": 2.5,
    "highlight_seconds": 4,
    "flash_seconds": 0.22,
    "idle_animations": True,
    "ink": "#ffffff",
    "person_ink": "#ffffff",
    "notice_ink": "#ffffff",
    "status_ink": "#d8d8d8",
}
V1_UI_COLORS = {
    "control_hover": "#303030",
    "control_divider": "#373737",
    "control_muted_ink": "#9e9e9e",
    "control_faint_ink": "#8c8c8c",
}
V1_REORDER_TABS = True

# The family the kit sets text in when a role names none (v1: tests/window and the app, prFontFamilyGeneric(SystemUi)).
DEFAULT_FAMILY = "system-ui"

# The palette slots of Prax's kit (pr/kit_theme.h PrKitPalette). theme.star's palettes carry more colours than the kit
# has slots (the cursor's, the credits'); only these go to the kit.
KIT_PALETTE_SLOTS = [
    "accent", "accentWeak", "textSelection", "accentText", "accentHover", "accentPress", "success", "warning", "danger",
    "bg0", "bg1", "bg2", "bg3", "bg4", "bgViewport", "line1", "line2", "line3",
    "text1", "text2", "text3", "text4", "textInverse", "hudFill", "hudBorder", "axisX", "axisY", "axisZ", "axisW",
]

# What a tab that is not an AI's is called, by kind, unless the layer's tab_labels says otherwise (v1:
# policy/rules/config.json tab_labels, window.star _titles). The window's dashboard tab is v1's "sprint".
DEFAULT_TAB_LABELS = {"sprint": "Dashboard"}
_LABEL_KIND = {"dashboard": "sprint"}

# The line under a script that failed to compile, or whose view failed to run, over the last good view.
SCRIPT_ERROR_PREFIX = "script error: "
SCRIPT_ERROR_SUFFIX = " - showing the last good version"

def _theme(layer):
    """The resolved theme of the settings layer. A layer that does not resolve fails the call, and the window keeps
    the last good layer it drew with."""
    resolved = resolve_theme(layer if type(layer) == "dict" else {})
    if not resolved["ok"]:
        fail("the settings layer does not resolve: " + resolved["error"])
    return resolved["theme"]

def _section(layer, name, defaults):
    out = dict(defaults)
    value = layer.get(name) if type(layer) == "dict" else None
    if type(value) == "dict":
        out.update(value)
    return out

def _hex_byte(n):
    digits = "0123456789abcdef"
    n = max(0, min(255, int(n)))
    return digits[n // 16] + digits[n % 16]

def _with_opacity(color, opacity):
    """#rrggbb at `opacity` as #rrggbbaa, as v1's faded() gives a colour its alpha."""
    if len(color) == 9:
        color = color[:7]
    return color + _hex_byte(opacity * 255 + 0.5)

def kit_theme(layer = {}):
    """The kit's theme, as v1's windowTheme makes it from the settings: its palette slots and its text roles."""
    theme = _theme(layer)
    tabs = theme["tab_style"]
    ui = _section(layer, "ui_style", V1_UI_STYLE)
    colors = _section(layer, "ui_colors", V1_UI_COLORS)
    colors.update(theme["ui_colors"])
    transcript = _section(layer, "transcript_style", V1_TRANSCRIPT_STYLE)
    prompt = theme.get("prompt_style", {})
    card = theme.get("message_card", {})
    fonts = _section(layer, "ui_fonts", {"ui": "", "mono": ""})
    palette = {}
    for slot in KIT_PALETTE_SLOTS:
        value = theme["palette"].get(slot)
        if value != None:
            palette[slot] = value

    # The named surface settings first (v1: src/view.cpp windowTheme, in its order).
    palette["bg0"] = colors.get("background", palette.get("bg0"))
    palette["bg1"] = _with_opacity(tabs["fill"], tabs.get("opacity", 1.0))
    palette["bg2"] = colors["control_hover"]
    palette["line2"] = colors["control_divider"]
    palette["axisX"] = transcript["ink"]
    palette["axisW"] = transcript["person_ink"]
    palette["axisY"] = transcript["notice_ink"]
    palette["axisZ"] = transcript["status_ink"]
    if "ink" in card:
        palette["textInverse"] = card["ink"]
    palette["text1"] = colors.get("control_ink", palette.get("text1"))
    palette["text3"] = colors["control_muted_ink"]
    palette["text4"] = colors["control_faint_ink"]
    if "ink" in prompt:
        palette["text2"] = prompt["ink"]

    # The person's own palette overrides last, as v1 applies them (src/view.cpp windowTheme, overrideColor).
    for slot, value in theme.get("ui_palette", {}).items():
        if slot in KIT_PALETTE_SLOTS:
            palette[slot] = value

    size = ui["body_size"]
    pitch = ui["line_pitch"]

    def role(weight, mono = False):
        return {"size": size, "line_height": pitch, "weight": weight, "mono": mono,
                "letter_spacing": ui["letter_spacing"]}

    out = {
        "variant": "light" if theme["theme_mode"] == "light" else "dark",
        "palette": palette,
        "types": {
            "body": role(ui["normal_weight"]),
            "display": dict(role(ui["normal_weight"]), size = card.get("text_size", 34), line_height = ui["display_line_height"] * card.get("text_size", 34)),
            "body_small": dict(role(ui["normal_weight"]), size = ui["label_size"], line_height = ui["small_line_height"] * ui["label_size"]),
            TAB_ROLE: role(tabs["weight"]),
            SELECTED_TAB_ROLE: role(tabs["selected_weight"]),
        },
        "default_family": DEFAULT_FAMILY,
    }
    if fonts["ui"]:
        out["ui_family"] = fonts["ui"]
    if fonts["mono"]:
        out["mono_family"] = fonts["mono"]
    return out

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
    ui = _section(layer, "ui_style", V1_UI_STYLE)
    transcript = _section(layer, "transcript_style", V1_TRANSCRIPT_STYLE)
    result = {
        "id": tab["id"],
        "selected": selected,
        "height": min(tabs["tab_height"], tabs["height"]),
        "align": "center",
        "margin_left": tabs["leading"] if index == 0 else tabs["gap"],
        "label": {
            "text": tab_title(tab, layer),
            "role": SELECTED_TAB_ROLE if selected else TAB_ROLE,
            "tone": "primary",
            "wrap": "auto",
            "preserve": True,
            "ink": tabs["selected_ink"] if selected else tabs["ink"],
        },
    }
    if tabs.get("reserve_width", True):
        # As wide as the title in either weight, so a tab does not move when it is selected (src/view.cpp tabAdvance).
        result["reserve"] = [TAB_ROLE, SELECTED_TAB_ROLE]
    if selected:
        # The selected tab is a filled, rounded pill with no accent rule under it; it breathes, and flashes when chosen
        # (src/view.cpp strip and highlight, the SDR branch), unless idle animations are off.
        result["radius"] = tabs["selected_radius"]
        result["bottom_rule"] = False
        energy = transcript["highlight_energy"] if transcript["idle_animations"] else 0
        if energy:
            result["pulse"] = {
                "color": tabs["selected_fill"],
                "opacity": tabs["selected_opacity"],
                "energy": energy,
                "pulse": ui["highlight_sdr_pulse"],
                "flash": ui["highlight_sdr_flash"],
                "period": transcript["highlight_seconds"],
                "flash_seconds": transcript["flash_seconds"],
            }
        else:
            result["background"] = _with_opacity(tabs["selected_fill"], tabs["selected_opacity"])
    return result

def header(state, layer = {}):
    """The window's header: its tabs (`state`, the window's `tabs` section: {"tabs": [{"id", "kind", "ai", "title"}],
    "selected": id}) in the strip's order, and the line under them. A tab shows no dot for work or unread messages: v1's
    strip has none (v1.0.80 src/view.cpp strip); work shows in the knight rider bar."""
    theme = _theme(layer)
    tabs = theme["tab_style"]
    colors = _section(layer, "ui_colors", V1_UI_COLORS)
    colors.update(theme["ui_colors"])
    selected = state.get("selected", "")
    shown = state.get("tabs", [])
    reorder = layer.get("reorder_tabs", V1_REORDER_TABS) if type(layer) == "dict" else V1_REORDER_TABS
    row_height = tabs["height"] + theme["strip_border_height"]
    strip = {
        "kind": "tab_strip",
        "key": "ai_tabs",
        "size": "lg",
        "direction": "row",
        "flex": "fixed",
        "reorderable": reorder == True,
        "height": row_height,
        "grow": True,
        # An AI's tab has a prompt and a terminal's a shell, which hold the keyboard whatever was clicked: Left and Right
        # are the caret's there (v1: the prompt takes the focus back every round). Only a dashboard's leaves it to the
        # strip.
        "keys": any([tab["id"] == selected and tab.get("kind") == "dashboard" for tab in shown]),
        "tabs": [_tab(tab, i, tab["id"] == selected, tabs, layer) for i, tab in enumerate(shown)],
    }
    return {"kind": "column", "key": "header", "flex": "fixed", "children": [
        # The strip's fill reaches across the window (v1: Part::StripRow).
        {"kind": "row", "key": "header_row", "flex": "fixed", "height": row_height, "align": "start",
         "fill": _with_opacity(tabs["fill"], tabs.get("opacity", 1.0)), "children": [strip]},
        # The kit's strip is a px taller than its row, so its own rule lies over the line's top, but only as far as the
        # tabs reach: the line draws that rule as its own top, so that it is one line across the window (v1:
        # src/view.cpp strips, Part::TabDivider).
        {"kind": "row", "key": "header_line", "flex": "fixed", "height": theme["tab_divider_height"],
         "fill": tabs["divider"],
         "border": {"top": {"width": theme["strip_border_height"], "color": colors["control_divider"]}}},
    ]}

def header_height(layer = {}):
    """How far down the window its header reaches, px."""
    theme = _theme(layer)
    return theme["tab_style"]["height"] + theme["strip_border_height"] + theme["tab_divider_height"]

def window_panel(children):
    """The window itself: the canvas, with `children` down it."""
    return {
        "kind": "panel",
        "key": "window",
        "background": "app",
        "overflow": "clip",
        "width_percent": 100,
        "height_percent": 100,
        "children": children,
    }

def view(state, layer = {}):
    """This view's part of the window: its nodes, for window.star. A window with no tab has no header (v1: strips)."""
    tabs = state.get("tabs", {})
    return [header(tabs, layer)] if tabs.get("tabs") else []

def tab_view(state, layer = {}):
    """A window of the header alone."""
    return window_panel([header(state, layer)])

# Left on a strip's first tab and Right on its last step round to the other end, as the window's tab_navigation binding
# does, unless tab_navigation_wrap is false (v1.0.80: src/view.cpp, the strip's arrows at its ends;
# policy/rules/client/window.star select_tab, tab_navigation_wrap default true). Where the kit stops, the strip says
# strip_end and the game answers here.
V1_TAB_NAVIGATION_WRAP = True

def _strip_end(tabs, key, layer):
    wrap = layer.get("tab_navigation_wrap", V1_TAB_NAVIGATION_WRAP) if type(layer) == "dict" else V1_TAB_NAVIGATION_WRAP
    ids = [t["id"] for t in tabs.get("tabs", [])]
    if wrap != True or not ids:
        return []
    return [{"do": "select_tab", "id": ids[-1] if key == "left" else ids[0]}]

def event(state, event, layer = {}):
    """What the strip's events do (app/window_prax/elements/tab_strip.h); [] for another's event."""
    kind = event["kind"]
    if kind == "tab_chosen":
        return [{"do": "select_tab", "id": event["id"]}]
    if kind == "tab_moved":
        return [{"do": "move_tab", "id": event["id"], "to": event["to"], "strip": event["order"], "select": True}]
    if kind == "tab_clicked":
        # A click on the selected tab opens its session menu (v1: src/view.cpp routeSessionMenu).
        return [{"do": "open_session_menu"}]
    if kind == "strip_end":
        return _strip_end(state.get("tabs", {}), event["key"], layer)
    return []

def with_error(view, error, layer = {}):
    """`view`, the last good one, with one line under its header naming a script that failed to compile or to run."""
    palette = resolve_theme(layer if type(layer) == "dict" else {})
    if not palette["ok"]:
        palette = resolve_theme({})
    first = error.split("\n")[0]
    out = dict(view)
    children = list(view.get("children", []))
    out["children"] = children[:1] + [{
        "kind": "label",
        "key": "script_error",
        "text": SCRIPT_ERROR_PREFIX + first + SCRIPT_ERROR_SUFFIX,
        "role": "body",
        "tone": "primary",
        "wrap": "auto",
        "preserve": True,
        "ink": palette["theme"]["palette"]["danger"],
    }] + children[1:]
    return out

def test_tab_view_selects_and_orders():
    view = tab_view({"tabs": [{"id": "2", "kind": "ai", "ai": "ada"}, {"id": "3", "kind": "ai", "ai": "bo"},
                              {"id": "1", "kind": "dashboard", "title": "sprint"}], "selected": "3"})
    strip = view["children"][0]["children"][0]["children"][0]
    if [t["id"] for t in strip["tabs"]] != ["2", "3", "1"]:
        fail("tabs out of order")
    if strip["tabs"][0]["selected"] or not strip["tabs"][1]["selected"]:
        fail("wrong tab selected")
    if "pulse" in strip["tabs"][0] or "pulse" not in strip["tabs"][1]:
        fail("only the selected tab is filled")
    if [t["label"]["text"] for t in strip["tabs"]] != ["Ada", "Bo", "Dashboard"]:
        fail("titles are not v1's")

def test_only_a_dashboards_tab_has_the_arrows():
    tabs = [{"id": "1", "kind": "dashboard", "title": "sprint"}, {"id": "2", "kind": "ai", "ai": "ada"}]
    for selected, keys in [("1", True), ("2", False), ("", False)]:
        strip = header({"tabs": tabs, "selected": selected})["children"][0]["children"][0]
        if strip["keys"] != keys:
            fail("the arrows are the strip's on a dashboard's tab alone")

def test_palette_overrides_come_last():
    theme = kit_theme({"ui_palette": {"bg1": "#123456"}})
    if theme["palette"]["bg1"] != "#123456":
        fail("a person's ui_palette is overwritten by the surface settings")

def test_strip_events():
    state = {"tabs": {"tabs": [{"id": "1"}, {"id": "2"}, {"id": "3"}], "selected": "1"}}
    if event(state, {"kind": "tab_chosen", "id": "2"}) != [{"do": "select_tab", "id": "2"}]:
        fail("a tab chosen is selected")
    if event(state, {"kind": "tab_moved", "id": "1", "to": 2, "order": ["1", "2", "3"]}) != [
        {"do": "move_tab", "id": "1", "to": 2, "strip": ["1", "2", "3"], "select": True},
    ]:
        fail("a tab dragged is moved")
    if event(state, {"kind": "strip_end", "key": "left"}) != [{"do": "select_tab", "id": "3"}]:
        fail("Left on the first tab steps round to the last")
    if event(state, {"kind": "strip_end", "key": "right"}) != [{"do": "select_tab", "id": "1"}]:
        fail("Right on the last tab steps round to the first")
    if event(state, {"kind": "strip_end", "key": "left"}, {"tab_navigation_wrap": False}) != []:
        fail("tab_navigation_wrap false stops at the ends")
    if event(state, {"kind": "key", "chord": "A", "repeat": False}) != []:
        fail("another view's event is not the strip's")
