"""The menus that drop from the window's header: what each shows, its words, its look and what its events do.

The session menu (docs/ui-spec/07-cards-menus-bars-b.md, 7.15 and 7.16; v1.0.80 src/view.cpp sessionDropMenu) lists the
selected AI's live sessions under its tab, newest first: a light in the colour its AI's cursor is drawn in, its name, and
a mark on the one the tab shows. The engine's element (app/window_prax/elements/drop_menu.h) lays it out and has the
gesture; its keys are the rules' (window_rules.star session_menu_chords). The node is given while the menu is closed too,
so that it opens on the press itself.
"""

load("scripts/views/session_labels.star", "session_unnamed")
load("scripts/views/window_config.star", "client_config")
load("scripts/views/window_rules.star", "archive_chord", "session_menu_chords")
load("scripts/views/window_tabs.star", "TAB_ROLE")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

SESSION_MENU = "session_menu"

# A click on the selected tab opens a menu with something else to show: two sessions or more. The keys open it with one.
CLICK_ROWS = 2

# The light: half an em across, with half an em after it.
LIGHT_EM = 0.5
LIGHT_GAP_EM = 0.5

# What the menu's shape takes from the tab it drops from when the settings leave it out.
_MENU_DEFAULTS = {"join": True, "join_radius": 10, "mark": "✓"}

def _oklch(style, name):
    return "oklch(" + " ".join([str(float(style["cursor_" + name + "_" + part])) for part in ["lightness", "chroma", "hue"]]) + ")"

def light_color(look, config):
    """A session's light, in the colour the window draws that cursor: the scanner's at work, red when it is down, the
    prompt's grey otherwise (v1: "the circle should correspond to the cursor color for the AI")."""
    if look == "pulse":
        return config["transcript_style"].get("scanner_ink", config["tab_style"]["selected_fill"])
    if look == "red":
        return _oklch(config["ui_style"], "down")
    return config["tab_style"]["ink"]

def session_menu(state, layer = {}):
    """The session menu of the selected tab; a tab with none of its own (a dashboard, a terminal) offers no rows."""
    config = client_config(layer)
    menu = dict(_MENU_DEFAULTS)
    menu.update(config.get("account_menu", {}))
    flags = config["ui_flags"]
    selected = state["tabs"].get("selected", "")
    section = state.get("menu", {})
    return {
        "kind": "drop_menu",
        "key": SESSION_MENU,
        "tab": selected,
        "anchor": "tab:" + selected,
        "anchor_label": "tab:" + selected + ":label",
        "rows": [{
            "id": row["id"],
            "label": row["name"] or session_unnamed(),
            "light": light_color(row["look"], config),
            "shown": row["shown"],
        } for row in section.get("sessions", [])],
        "click_rows": CLICK_ROWS,
        "blocked": (bool(state.get("picker", {}).get("kind")) or section.get("open", "") not in ["", "session"] or bool(state.get("modal", {}).get("open")) or
                    bool(state.get("link", {}).get("holds"))),
        "believed_open": section.get("open", "") == "session",
        "wrap": flags.get("session_menu_wrap_sessions", True),
        "repeats": flags.get("session_menu_repeats", True),
        "tab_move_threshold": menu["tab_move_threshold"],
        "tab_move_bias": menu["tab_move_bias"],
        "keys": session_menu_chords(state, config),
        "fill": menu["fill"],
        "radius": menu["radius"],
        "gap": menu["gap"],
        "row_height": menu["row_height"],
        "padding_x": menu["padding_x"],
        "em": config["ui_style"]["body_size"],
        "max_width_em": menu["max_width_em"],
        "light_em": LIGHT_EM,
        "light_gap_em": LIGHT_GAP_EM,
        "hover_fill": menu["hover_fill"],
        "hover_opacity": menu["hover_opacity"],
        # The unselected tab's face, on one line.
        "label": {"role": TAB_ROLE, "tone": "primary", "wrap": "clip", "preserve": True, "ink": menu["ink"]},
        "mark": menu["mark"],
        "mark_ink": menu["mark_ink"],
        "join": menu["join"],
        "join_radius": menu["join_radius"],
        "anchor_radius": config["tab_style"]["selected_radius"],
    }

def view(state, layer = {}):
    """The menus' nodes, over the page. None in a window with no tab."""
    return [session_menu(state, layer)] if state.get("tabs", {}).get("tabs") else []

# What each happening sounds like (docs/ui-spec/07-cards-menus-bars-b.md 7.16, "Sounds"). A pick's cue is
# select_session's own. A menu that a tab key carried to its tab has the tab's cue alone, and one that closes by itself,
# or by a press off it, none.
OPEN_CUE = "session_menu_open"
STEP_CUE = "step"
DISMISS_CUE = "menu_close"   # silent as shipped

def _cue(name):
    return [{"do": "sound", "cue": name}]

def event(state, event, layer = {}):
    """What a menu's events do (app/window_prax/elements/drop_menu.h); [] for another's event."""
    if event.get("menu") != SESSION_MENU:
        return []
    kind = event["kind"]
    if kind == "menu_opened":
        return [{"do": "menu_shown"}] + (_cue(OPEN_CUE) if event["by"] in ["click", "keys"] else [])
    if kind == "menu_moved":
        return _cue(STEP_CUE)
    if kind == "menu_picked":
        return [{"do": "select_session", "id": event["row"]}]
    if kind == "menu_closed":
        actions = [{"do": "menu_hidden"}]
        if event["by"] == "escape":
            actions += _cue(DISMISS_CUE)
        if event["by"] == "pass" and event.get("row") and archive_chord(state, event["chord"], client_config(layer)):
            # The close key asks about the session lit in the menu, not the one the tab shows.
            actions.append({"do": "archive_lit", "id": event["row"]})
        return actions
    return []

_TEST_STATE = {
    "window": {"platform": "linux"},
    "tabs": {"tabs": [{"id": "8", "kind": "ai", "ai": "ada"}, {"id": "9", "kind": "terminal"}], "selected": "8"},
    "session": {"id": "31", "ai": "ada"},
    "prompt": {"empty": True},
    "modal": {"open": ""},
    "find": {"open": False},
    "menu": {"open": "", "sessions": [
        {"id": "44", "name": "", "look": "pulse", "shown": False},
        {"id": "31", "name": "the build", "look": "red", "shown": True},
        {"id": "30", "name": "notes", "look": "outline", "shown": False},
    ]},
}

def test_rows():
    layer = {"transcript_style": {"scanner_ink": "#010203"}, "tab_style": {"ink": "#040506"}}
    node = view(_TEST_STATE, layer)[0]
    if [(r["id"], r["label"], r["shown"]) for r in node["rows"]] != [("44", session_unnamed(), False), ("31", "the build", True), ("30", "notes", False)]:
        fail("the rows are the sessions in order, an unnamed one in the words for it: " + str(node["rows"]))
    lights = [r["light"] for r in node["rows"]]
    if lights[0] != "#010203" or not lights[1].startswith("oklch(") or lights[2] != "#040506":
        fail("each light is its cursor's colour: " + str(lights))
    if light_color("pulse", client_config({"tab_style": {"selected_fill": "#0a0b0c"}})) != "#0a0b0c":
        fail("with no scanner_ink the light at work is the selected tab's fill")
    if node["anchor"] != "tab:8" or node["blocked"] or node["believed_open"]:
        fail("it drops from the selected tab")

def test_state():
    if not session_menu(dict(_TEST_STATE, modal = {"open": "archive"}))["blocked"]:
        fail("no menu over a card")
    if not session_menu(dict(_TEST_STATE, menu = {"open": "account", "sessions": []}))["blocked"]:
        fail("nor over another menu")
    if not session_menu(dict(_TEST_STATE, link = {"ready": False, "holds": True}))["blocked"]:
        fail("nor under the Disconnected card")
    if not session_menu(dict(_TEST_STATE, menu = {"open": "session", "sessions": []}))["believed_open"]:
        fail("what the window believes is told")
    if view({"tabs": {"tabs": []}}) != []:
        fail("a window with no tab has no menu")

def test_events():
    def of(kind, **fields):
        return event(_TEST_STATE, dict({"kind": kind, "menu": SESSION_MENU}, **fields))
    if [a["do"] for a in of("menu_opened", tab = "8", by = "keys")] != ["menu_shown", "sound"]:
        fail("the menu opens with its cue")
    if of("menu_opened", tab = "8", by = "tab") != [{"do": "menu_shown"}]:
        fail("carried along a tab key, the tab's cue is the one")
    if of("menu_picked", row = "30") != [{"do": "select_session", "id": "30"}]:
        fail("a row picked is shown")
    if of("menu_closed", by = "escape") != [{"do": "menu_hidden"}, {"do": "sound", "cue": DISMISS_CUE}]:
        fail("Escape closes it with the cue for that")
    if of("menu_closed", by = "outside") != [{"do": "menu_hidden"}]:
        fail("a press off the menu closes it in silence")
    if of("menu_closed", by = "pass", chord = "Command+W", row = "30") != [{"do": "menu_hidden"}, {"do": "archive_lit", "id": "30"}]:
        fail("the close key asks about the lit session")
    if of("menu_closed", by = "pass", chord = "Command+N", row = "30") != [{"do": "menu_hidden"}]:
        fail("a new session is not about it")
    if event(_TEST_STATE, {"kind": "tab_chosen", "id": "8"}) != []:
        fail("another part's event is not the menus'")
