"""The window's header, for the Prax window (app/window_prax): the strips of tabs, the clock and the line under them.

The game's half of the window: what the strip shows, in what order, in which words, and every size, colour and choice it
is drawn with, down to the kit's control size, the label's wrap and the root's overflow. The engine
(app/window_prax/elements/) only declares what this returns through Prax's kit, one kit call per node; it holds no word,
colour, size or choice of its own, and refuses a value it does not know.

v1.0.80 is the specification: the strip is src/view.cpp's strip() and its theme is windowTheme() (src/view.cpp), with
the values of policy/rules/config.json. Every value comes from the settings layer over the defaults here and in
theme.star (drawn_theme), so a change to the layer, or to this file or theme.star, is drawn on the next frame with no
restart (docs/ui-customization.md).
"""

load("scripts/views/theme.star", "drawn_theme")
load("scripts/views/window_accounts.star", "open_picker")
load("scripts/views/window_config.star", "TAB_NAVIGATION", "client_config")
load("scripts/views/window_dashboard.star", "shows_page")
load("scripts/views/window_layout.star", "accepts", "move", "placed")
load("scripts/views/window_rules.star", "arrow_step", "clock_text", "tab_groups")
load("scripts/views/window_words.star", "ACCOUNT_AUTO", "ACCOUNT_AUTO_NAMED", "ACCOUNT_NAMED", "ACCOUNT_NONE", "NEW_TERMINAL_BUTTON", "fill")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# v1 sets a tab's title in the kit's MonoNum role at tab_style.weight, and the selected tab's in MonoStrong at
# tab_style.selected_weight (src/view.cpp kTabRole, kSelectedTabRole and windowTheme): two roles, so the two weights can
# differ. Both are the ui family (mono false), at the body size and line pitch.
TAB_ROLE = "mono_num"
SELECTED_TAB_ROLE = "mono_strong"

# The clock and the control under a tab's title: the kit's small role, in the transcript's status ink (v1: src/view.cpp
# strips and accountDropdown, kStatusTone).
SMALL_ROLE = "meta"
SMALL_TONE = "axis_z"

# Where a "+" after the last tab opens a terminal: a window with no Command-T to hand (v1: src/main_ios.cpp).
NEW_TERMINAL_PLATFORMS = ["ios"]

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
    "highlight_hdr_floor": 0.1,
    "highlight_hdr_pulse": 0.1,
    "highlight_hdr_flash": 1.25,
}
V1_TRANSCRIPT_STYLE = {
    "highlight_energy": 2.5,
    "highlight_seconds": 4,
    "flash_seconds": 0.22,
    "idle_animations": True,
    "battery_animation_idle_seconds": 0,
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
# policy/rules/config.json tab_labels, window.star _titles). The tab a window has while its server lists no dashboard is
# v1's "sprint"; a dashboard of the server's has its own name, unless the layer has a label for "dashboard".
DEFAULT_TAB_LABELS = {"sprint": "Dashboard"}
_LABEL_KIND = {"dashboard": "sprint"}

# The line under a script that failed to compile, or whose view failed to run, over the last good view.
SCRIPT_ERROR_PREFIX = "script error: "
SCRIPT_ERROR_SUFFIX = " - showing the last good version"

def _theme(layer):
    """The resolved theme of the settings layer. A layer that does not resolve fails the call, and the window keeps
    the last good layer it drew with."""
    resolved = drawn_theme(layer if type(layer) == "dict" else {})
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
    shipped = client_config(layer)["ui_style"]
    # What nothing below sets stays the kit's own dark palette, as v1's does (a scroll bar's line3, the accents); a mode
    # v1 does not have draws from the theme's.
    palette = {}
    for slot in KIT_PALETTE_SLOTS:
        value = theme["palette"].get(slot) if theme["theme_mode"] != "dark" else None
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
            # A picker's lit row, and its others (src/view.cpp windowTheme, kAccountRole).
            "strong": role(card.get("email_weight", 700)),
            "caption": role(card.get("unselected_weight", 400)),
            "display": dict(role(ui["normal_weight"]), size = card.get("text_size", 34), line_height = ui["display_line_height"] * card.get("text_size", 34)),
            "body_small": dict(role(ui["normal_weight"]), size = ui["label_size"], line_height = ui["small_line_height"] * ui["label_size"]),
            TAB_ROLE: role(tabs["weight"]),
            SELECTED_TAB_ROLE: role(tabs["selected_weight"]),
            SMALL_ROLE: dict(role(ui["normal_weight"]), size = shipped["meta_size"],
                             line_height = shipped["meta_line_height"] * shipped["meta_size"]),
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
    kind = tab.get("kind") if tab.get("url") else _LABEL_KIND.get(tab.get("kind"), tab.get("kind"))
    return labels.get(kind, tab.get("title", ""))

def in_groups(state, layer = {}):
    """`state` with its tabs in the order the window shows them, each with its "group": the groups in the layer's
    tab_groups order, then those of the kinds none of them takes (v1: src/model.cpp set_tab_groups). The window's own
    order holds within a group, until the person moves a tab into another (window_layout.star)."""
    if not state.get("tabs", {}).get("tabs"):
        return state
    tabs = state["tabs"]
    return dict(state, tabs = dict(tabs, tabs = placed(tabs["tabs"], tabs.get("layout", []), tab_groups(client_config(layer), []))))

def account_caption(account, auto):
    """What the control under a tab's title says: `account` is {"label", "auto": the session picks it by itself},
    `auto` that choice's own name (v1: src/frame_host.cpp accountCaption)."""
    label = account.get("label", "")
    if account.get("auto"):
        return fill(ACCOUNT_AUTO_NAMED, auto = auto, account = label) if label else fill(ACCOUNT_AUTO, auto = auto)
    return fill(ACCOUNT_NAMED, account = label) if label else ACCOUNT_NONE

def _caption(tab, layer):
    """The account control under the selected AI's title, when the accounts are not a card in the window's middle
    (centered_account_menu false); None otherwise."""
    config = client_config(layer)
    if config.get("centered_account_menu", False) or tab.get("kind", "ai") != "ai" or not tab.get("account"):
        return None
    ui = config["ui_style"]
    return {
        "text": account_caption(tab["account"], config.get("account_auto_label", "auto")),
        "role": SMALL_ROLE,
        "tone": SMALL_TONE,
        "button_height": ui["meta_line_height"] * ui["meta_size"] + ui["account_anchor_extra_height"],
        "icon_size": ui["meta_size"] * ui["account_chevron_scale"],
        "fill": config["transcript_style"]["fill"],
    }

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
    caption = _caption(tab, layer) if selected else None
    if caption != None:
        result["caption"] = caption
        result["height"] = tabs["height"]
    if selected:
        # The selected tab is a filled, rounded pill with no accent rule under it; it breathes, and flashes when chosen
        # (src/view.cpp strip and highlight), unless idle animations are off.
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
                "battery_idle_seconds": transcript["battery_animation_idle_seconds"],
                "hdr_floor": ui["highlight_hdr_floor"],
                "hdr_pulse": ui["highlight_hdr_pulse"],
                "hdr_flash": ui["highlight_hdr_flash"],
            }
        else:
            result["background"] = _with_opacity(tabs["selected_fill"], tabs["selected_opacity"])
    return result

def _strips(shown, selected, theme, layer, last_grows):
    """One strip for each group of tabs, side by side: a tab is dragged within its own, or into another where a group
    accepts it (v1: src/view.cpp strips)."""
    tabs = theme["tab_style"]
    exchange = any([g["accepts_from"] for g in tab_groups(client_config(layer), [])])
    reorder = layer.get("reorder_tabs", V1_REORDER_TABS) if type(layer) == "dict" else V1_REORDER_TABS
    strips = []
    for i, tab in enumerate(shown):
        group = tab.get("group", tab.get("kind", "ai"))
        if not strips or strips[-1]["key"] != "tabs:" + group:
            strips.append({
                "kind": "tab_strip",
                "key": "tabs:" + group,
                "size": "lg",
                "direction": "row",
                "flex": "fixed",
                "reorderable": reorder == True,
                "exchange": exchange,
                # An AI's tab has a prompt and a terminal's a shell, which hold the keyboard whatever was clicked: Left and
                # Right are the caret's there (v1: the prompt takes the focus back every round). A
                # dashboard's page has them too; only one with no page leaves them to the strip.
                "keys": any([t["id"] == selected and t.get("kind") == "dashboard" and not t.get("url") for t in shown]),
                "height": tabs["height"] + theme["strip_border_height"],
                "tabs": [],
            })
        strips[-1]["tabs"].append(_tab(tab, i, tab["id"] == selected, tabs, layer))
    if strips and last_grows:
        strips[-1]["grow"] = True   # the row's empty end takes a dropped tab
    return strips

def strip_height(state, layer):
    """How tall the header is, a camera housing and the line under the tabs with it; 0 for a window that has none."""
    node = header(state, layer)
    height = 0
    for child in node["children"] if node != None else []:
        height += child["height"]
    return height

def _notch_lanes(notch, width, row_height, ui):
    """Where a camera housing over the header leaves room: None when it is not over it, else {"lane": the tabs' width
    left of it, "gap": the housing with its margins}, or {} when either side is too narrow to use."""
    if not notch or notch["right"] <= notch["left"] or notch["bottom"] <= 0 or notch["top"] >= row_height:
        return None
    if notch["left"] >= width or notch["right"] <= 0:
        return None
    left = max(0, min(notch["left"] - ui["notch_margin"], width))
    right = max(0, min(notch["right"] + ui["notch_margin"], width))
    if left < ui["notch_min_lane_width"] or width - right < ui["notch_min_lane_width"]:
        return {}
    return {"lane": left, "gap": right - left}

def header(state, layer = {}):
    """The window's header (v1: src/view.cpp strips): its tabs (`state` is the window's), the clock at the
    end, and the line under them. A tab shows no dot for work or unread messages: v1's strip has none; work shows in
    the knight rider bar. None for a window with no tab, no clock and no camera housing over it."""
    state = in_groups(state, layer)
    theme = _theme(layer)
    config = client_config(layer)
    ui = config["ui_style"]
    tabs = theme["tab_style"]
    colors = _section(layer, "ui_colors", V1_UI_COLORS)
    colors.update(theme["ui_colors"])
    if not config.get("show_tabs", True):
        return None
    window = state.get("window", {})
    shown = state.get("tabs", {}).get("tabs", [])
    clock = clock_text(state.get("clock"), config)
    row_height = tabs["height"] + theme["strip_border_height"]
    notch = window.get("notch") if config["ui_flags"].get("notch_aware", True) else None
    lanes = _notch_lanes(notch, window.get("width", 0), row_height, ui)
    if not shown and not clock and lanes == None:
        return None
    plus = window.get("platform") in NEW_TERMINAL_PLATFORMS and state.get("terminal", {}).get("available", False)
    strip_fill = _with_opacity(tabs["fill"], tabs.get("opacity", 1.0))
    row = {
        "kind": "tab_row",
        "key": "header_row",
        "height": row_height,
        # The strips' fill reaches across the window (v1: Part::StripRow).
        "fill": strip_fill,
        "children": _strips(shown, state.get("tabs", {}).get("selected", ""), theme, layer, not plus),
    }
    if plus:
        row["children"].append({"kind": "button", "key": "new_terminal", "text": NEW_TERMINAL_BUTTON, "variant": "ghost",
                                "size": "lg", "flex": "fixed", "self": "center"})
    if clock:
        row["trailing"] = {
            "text": clock,
            "role": SMALL_ROLE,
            "tone": SMALL_TONE,
            "ink": config["ui_colors"]["clock_ink"],
            "size": ui["clock_size"],
            "margin_left": ui["clock_margin_left"],
            "margin_right": ui["clock_margin_right"],
            "margin_top": ui["clock_offset_y"],
        }
    children = [row]
    if lanes:
        row["height"] = max(row_height, notch["bottom"])
        row["lane_width"] = lanes["lane"]
        row["gap"] = lanes["gap"]
    elif lanes != None:
        # Too little room beside the housing: the header stands under it.
        children = [{"kind": "row", "key": "header_band", "flex": "fixed", "height": notch["bottom"], "fill": strip_fill}, row]
    return {"kind": "column", "key": "header", "flex": "fixed", "children": children + [
        # The kit's strip is a px taller than its row, so its own rule lies over the line's top, but only as far as the
        # tabs reach: the line draws that rule as its own top, so that it is one line across the window (v1:
        # src/view.cpp strips, Part::TabDivider).
        {"kind": "row", "key": "header_line", "flex": "fixed", "height": theme["tab_divider_height"],
         "fill": tabs["divider"],
         # A conversation taller than its page slides under this line, which is then the one line there.
         "level": 2,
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
    """This view's part of the window: its nodes, for window.star."""
    node = header(state, layer)
    return [node] if node != None else []

def tab_view(state, layer = {}):
    """A window of the header alone."""
    return window_panel(view(state, layer))

# Left on a strip's first tab and Right on its last step on across the strips as the window's own key for that arrow does
# (tab_navigation), round the ends unless tab_navigation_wrap is false (v1.0.80: src/view.cpp strip, "the key steps as its
# Command chord does"; policy/rules/client/window.star). Where the kit stops, the strip says strip_end and the game
# answers here.
def _strip_end(state, key, layer):
    tabs = state.get("tabs", {})
    ids = [t["id"] for t in tabs.get("tabs", [])]
    to = arrow_step(state, {"left": "ArrowLeft", "right": "ArrowRight"}[key], layer)
    if to == None or to >= len(ids) or tabs.get("selected") not in ids or ids[to] == tabs["selected"]:
        return []
    return [{"do": "select_tab", "id": ids[to]}]

def _moved(state, event, layer, select):
    shown = in_groups(state, layer)["tabs"]["tabs"]
    group = event["strip"][len("tabs:"):]
    source = [t["group"] for t in shown if t["id"] == event["id"]]
    if not source or not accepts(tab_groups(client_config(layer), []), source[0], group):
        return []
    actions = move(shown, state["tabs"].get("layout", []), event["id"], group, event["to"], select)
    # The tab in front stays so: chosen again, a dashboard's would go back to its own address.
    return [a for a in actions if a != {"do": "select_tab", "id": state["tabs"].get("selected")}]

def event(state, event, layer = {}):
    """What the strip's events do (app/window_prax/elements/tab_strip.h); [] for another's event."""
    kind = event["kind"]
    if kind == "tab_chosen":
        return [{"do": "select_tab", "id": event["id"]}]
    if kind == "tab_moved":
        # The tab already in front stays in front.
        return _moved(state, event, layer, False)
    if kind == "tab_received":
        # Dropped on another group's strip. What shows stays, as in v1.
        return _moved(state, event, layer, False)
    if kind == "tab_clicked" and shows_page(state):
        # A click on the selected dashboard goes back to its own address (v1: src/view.cpp select).
        return [{"do": "select_tab", "id": event["id"]}]
    if kind == "tab_caption":
        return open_picker("account")
    if kind == "pressed" and event["key"] == "new_terminal":
        return [{"do": "open_terminal"}]
    if kind == "strip_end":
        return _strip_end(state, event["key"], layer)
    return []

def with_error(view, error, layer = {}):
    """`view`, the last good one, with one line under its header naming a script that failed to compile or to run."""
    palette = drawn_theme(layer if type(layer) == "dict" else {})
    if not palette["ok"]:
        palette = drawn_theme({})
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
    view = tab_view({"tabs": {"tabs": [{"id": "2", "kind": "ai", "ai": "ada"}, {"id": "3", "kind": "ai", "ai": "bo"},
                              {"id": "1", "kind": "dashboard", "title": "sprint"}], "selected": "3"}}, _TEST_LAYER)
    strips = view["children"][0]["children"][0]["children"]
    if [[t["id"] for t in s["tabs"]] for s in strips] != [["1"], ["2", "3"]]:
        fail("a strip a group, in the groups' order")
    strip = strips[1]
    if strip["tabs"][0]["selected"] or not strip["tabs"][1]["selected"]:
        fail("wrong tab selected")
    if "pulse" in strip["tabs"][0] or "pulse" not in strip["tabs"][1]:
        fail("only the selected tab is filled")
    if [t["label"]["text"] for t in strip["tabs"]] != ["Ada", "Bo"]:
        fail("titles are not v1's")
    if "grow" in strips[0] or not strips[1]["grow"]:
        fail("the last strip takes the row's empty end")

# The settings these tests are of, so that changing a shipped one is never refused.
_TEST_LAYER = {
    "centered_account_menu": True,
    "show_tabs": True,
    "tab_groups": [{"id": "boards", "types": ["dashboard"]}, {"id": "ais", "types": ["ai"]}],
    "tab_labels": {"sprint": "Dashboard"},
    "tab_navigation": {"Command+ArrowLeft": -1, "Command+ArrowRight": 1},
    "tab_navigation_wrap": True,
    "clock": {"visible": True, "format": "{hour24}:{minute}"},
    "ui_flags": {"notch_aware": True},
    "ui_style": {"notch_margin": 10, "notch_min_lane_width": 200},
}
_TEST_TABS = {"tabs": [{"id": "2", "kind": "ai", "ai": "ada", "account": {"label": "work", "auto": False}}], "selected": "2"}

def _test_header(state, change = {}):
    node = header(state, dict(_TEST_LAYER, **change))
    return {n["key"]: n for n in node["children"]} if node != None else None

def test_clock_and_notch():
    clock = {"weekday": 4, "day": 24, "month": 12, "year": 2026, "hour": 9, "minute": 5, "second": 0}
    window = {"width": 1000, "height": 700, "platform": "macos"}
    row = _test_header({"window": window, "tabs": _TEST_TABS, "clock": clock})["header_row"]
    if row["trailing"]["text"] != "09:05" or "lane_width" in row:
        fail("the clock stands at the row's end")
    if _test_header({"window": window, "tabs": {}, "clock": {}}) != None:
        fail("nothing to show is no header")
    if "header_row" not in _test_header({"window": window, "tabs": {}, "clock": clock}):
        fail("the clock alone has the header")
    if _test_header({"window": window, "tabs": _TEST_TABS, "clock": clock}, {"show_tabs": False}) != None:
        fail("show_tabs false has none")
    over = dict(window, notch = {"left": 400, "top": 0, "right": 600, "bottom": 300})   # taller than any header
    row = _test_header({"window": over, "tabs": _TEST_TABS, "clock": clock})["header_row"]
    if [row["lane_width"], row["gap"], row["height"]] != [390, 220, 300]:
        fail("the row is split round the housing")
    under = _test_header({"window": dict(over, width = 700), "tabs": _TEST_TABS, "clock": clock})
    if under["header_band"]["height"] != 300 or "lane_width" in under["header_row"]:
        fail("with no room beside the housing the header stands under it")
    if "lane_width" in _test_header({"window": over, "tabs": _TEST_TABS, "clock": clock}, {"ui_flags": {"notch_aware": False}})["header_row"]:
        fail("notch_aware false leaves the row whole")

def test_account_caption():
    def tab(change):
        return _test_header({"tabs": _TEST_TABS}, change)["header_row"]["children"][0]["tabs"][0]
    if "caption" in tab({}):
        fail("a card in the window's middle has the accounts")
    if tab({"centered_account_menu": False})["caption"]["text"] != account_caption({"label": "work"}, "auto"):
        fail("the control names the account")
    if len({account_caption(a, "auto"): True for a in [{}, {"label": "work"}, {"auto": True}, {"auto": True, "label": "work"}]}) != 4:
        fail("no account, one, one picked by itself: each is said")

def test_new_terminal_button():
    def keys(platform, available):
        state = {"window": {"platform": platform}, "tabs": _TEST_TABS, "terminal": {"available": available}}
        return [n["key"] for n in _test_header(state)["header_row"]["children"]]
    if keys("ios", True) != ["tabs:ais", "new_terminal"] or keys("ios", False) != ["tabs:ais"] or keys("macos", True) != ["tabs:ais"]:
        fail("only a window with no key for it has the button")

def test_only_a_dashboards_tab_has_the_arrows():
    tabs = [{"id": "1", "kind": "dashboard", "title": "sprint"}, {"id": "2", "kind": "ai", "ai": "ada"}]
    for selected, keys in [("1", True), ("2", False), ("", False)]:
        strips = header({"tabs": {"tabs": tabs, "selected": selected}})["children"][0]["children"]
        if [s["keys"] for s in strips] != [keys, keys]:
            fail("the arrows are the strip's on a dashboard's tab alone")

def test_palette_overrides_come_last():
    theme = kit_theme({"ui_palette": {"bg1": "#123456"}})
    if theme["palette"]["bg1"] != "#123456":
        fail("a person's ui_palette is overwritten by the surface settings")

def test_strip_events():
    state = {"tabs": {"tabs": [{"id": "1"}, {"id": "2"}, {"id": "3"}], "selected": "1"}}
    if event(state, {"kind": "tab_chosen", "id": "2"}) != [{"do": "select_tab", "id": "2"}]:
        fail("a tab chosen is selected")
    if event(state, {"kind": "tab_moved", "strip": "tabs:ais", "id": "1", "to": 2, "order": ["1", "2", "3"]}, _TEST_LAYER) != [
        {"do": "move_tab", "id": "1", "to": 2, "strip": ["1", "2", "3"]},
    ]:
        fail("a tab dragged is moved, and the one in front stays")
    mixed = {"tabs": {"tabs": [{"id": "1"}, {"id": "4", "kind": "dashboard"}], "selected": "1"}}
    dropped = {"kind": "tab_received", "strip": "tabs:boards", "id": "1", "to": 0}
    if event(mixed, dropped, _TEST_LAYER) != []:
        fail("a group that accepts none takes none")
    open_layer = dict(_TEST_LAYER, tab_groups = [{"id": "boards", "types": ["dashboard"], "accepts_from": ["ais"]}, {"id": "ais", "types": ["ai"]}])
    if event(mixed, dropped, open_layer) != [{"do": "arrange_tabs", "tabs": [["1", "boards"], ["4", ""]]}]:
        fail("one that accepts it has it where it was dropped")
    # A drag keeps the tab that was already in front.
    beside = {"tabs": dict(mixed["tabs"], layout = [["1", "boards"], ["4", ""]], selected = "4")}
    drag = {"kind": "tab_moved", "strip": "tabs:boards", "order": ["1", "4"]}
    if event(beside, dict(drag, id = "4", to = 0), open_layer) != [{"do": "arrange_tabs", "tabs": [["4", ""], ["1", "boards"]]}]:
        fail("a drag of the dashboard in front is no ask for its own address")
    dragged = event(beside, dict(drag, id = "1", to = 1), open_layer)
    if not dragged or any([a["do"] == "select_tab" for a in dragged]):
        fail("a drag keeps the tab that was already in front")
    for change, want in [(_TEST_LAYER, False), (open_layer, True)]:
        if [s["exchange"] for s in header(mixed, change)["children"][0]["children"]] != [want, want]:
            fail("strips exchange tabs only where a group accepts some")
    if event(state, {"kind": "strip_end", "key": "left"}, _TEST_LAYER) != [{"do": "select_tab", "id": "3"}]:
        fail("Left on the first tab steps round to the last")
    if event(state, {"kind": "strip_end", "key": "right"}, _TEST_LAYER) != [{"do": "select_tab", "id": "2"}]:
        fail("Right at a strip's end steps into the next strip")
    if event(state, {"kind": "strip_end", "key": "left"}, dict(_TEST_LAYER, tab_navigation_wrap = False)) != []:
        fail("tab_navigation_wrap false stops at the ends")
    if event(state, {"kind": "strip_end", "key": "left"}, dict(_TEST_LAYER, tab_navigation = {})) != []:
        fail("an arrow the person bound to nothing steps nowhere")
    last = {"tabs": dict(state["tabs"], selected = "3")}
    if event(last, {"kind": "strip_end", "key": "right"}, dict(_TEST_LAYER, tab_navigation = {
        "Command+ArrowRight": 2, "Command+Shift+ArrowRight": 1,
    })) != [{"do": "select_tab", "id": "2"}]:
        fail("of two keys on the arrow, the first says how far it steps")
    if event(state, {"kind": "key", "chord": "A", "repeat": False}) != []:
        fail("another view's event is not the strip's")

def test_a_slot_v1_does_not_set_stays_the_kits():
    palette = kit_theme({})["palette"]
    for slot in ["line3", "accent", "accentWeak", "bg3"]:
        if slot in palette:
            fail(slot + " is Prax's own in v1.0.80 (src/view.cpp windowTheme): " + str(palette[slot]))
    if palette["line2"] == None or palette["text1"] == None:
        fail("what windowTheme sets is set")
    if kit_theme({"ui_palette": {"line3": "#123456"}})["palette"].get("line3") != "#123456":
        fail("the person's own slot is last")
    if "line3" not in kit_theme({"theme_mode": "high_contrast"})["palette"]:
        fail("a mode v1.0.80 has not draws from the theme's palette")

def test_the_account_under_the_tab_opens_the_accounts():
    if event({"tabs": {"tabs": [], "selected": ""}}, {"kind": "tab_caption", "strip": "ai_tabs", "id": "1"}) != open_picker("account"):
        fail("the control under the selected tab")
