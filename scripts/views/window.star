"""The window (app/window_prax): the one module of the game the engine calls by name.

The engine (app/engine/window_host.cpp) calls three functions here and nothing else of the game's:

  frame(state, layer)          what the window shows: {"theme", "view"}. Called only when the window's state, the settings
                               layer or a script changed; never for a still window, nor for an animation's frames.
  event(state, event, layer)   what an input means: a list of actions ({"do": name, ...}, app/engine/window_actions.h).
                               Called for what an element says happened, and for a key press no element took and
                               window_rules.star key_chords names
                               ({"kind": "key", "chord", "repeat"}).
  with_error(view, error, layer)   the last good view with a line naming a script that failed.

`state` is one section a part of the window (app/engine/window_state.h): window, lock, link, tabs, session, prompt, menu,
modal, find, terminal. While the window is locked only window, lock and link are there. Long data (a transcript's text,
an image's bytes) is not in it: its element reads that itself. What frame() shows must come from `state` and `layer`
alone: a fact read another way (sync_facts) would not have it called again.

This module only composes. Each part of the window is a module of its own, scripts/views/window_<name>.star, with
view(state, layer), its nodes, and event(state, event, layer), its actions, [] for an event that is not its own.
"""

load("scripts/views/window_dashboard.star", "shows_page", dashboard_event = "event", dashboard_kept = "KEPT", dashboard_view = "view")
load("scripts/views/window_rules.star", rules_event = "event")
load("scripts/views/window_tabs.star", "in_groups", "kit_theme", "window_panel", tabs_event = "event", tabs_view = "view", tabs_with_error = "with_error")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# What is not ported yet is still drawn by hand: this node shows it, in the room the ported parts leave.
HAND_DRAWN = {"kind": "legacy", "key": "page", "flex": "fill", "min_height": 0}

# The parts' event functions, asked in this order until one answers.
_EVENTS = [tabs_event, dashboard_event, rules_event]

def frame(state, layer = {}):
    """The kit theme and the tree of the whole window."""
    if state["lock"]["locked"] or state["modal"]["covers"]:
        # The lock screen and the dialogs are drawn by hand still, over the whole window.
        return {"theme": kit_theme(layer), "view": window_panel([HAND_DRAWN, dashboard_kept])}
    state = in_groups(state, layer)
    page = dashboard_view(state, layer)
    under = page if shows_page(state) else [HAND_DRAWN] + page
    return {"theme": kit_theme(layer), "view": window_panel(tabs_view(state, layer) + under)}

def event(state, event, layer = {}):
    """The actions an event asks for, [] for none."""
    state = in_groups(state, layer)   # the tabs in the order the person sees, for the keys that count them
    for of_part in _EVENTS:
        actions = of_part(state, event, layer)
        if actions:
            return actions
    return []

def with_error(view, error, layer = {}):
    """`view`, the last good one, with one line naming a script that failed to compile or to run."""
    return tabs_with_error(view, error, layer)

_TEST_STATE = {
    "window": {"width": 1000, "height": 780, "platform": "linux"},
    "lock": {"locked": False},
    "link": {"ready": True},
    "tabs": {"tabs": [{"id": "1", "kind": "ai", "ai": "ada", "title": "ada"}], "selected": "1"},
    "modal": {"open": "", "covers": False},
}

def test_frame_shows_the_header_and_the_page():
    keys = [n["key"] for n in frame(_TEST_STATE)["view"]["children"]]
    if keys != ["header", "page"]:
        fail("the window is its header and its page")

def test_a_locked_window_names_nothing():
    locked = {"window": _TEST_STATE["window"], "lock": {"locked": True}, "link": {"ready": True}}
    if [n["key"] for n in frame(locked)["view"]["children"]] != ["page", "dashboard"] or "url" in frame(locked)["view"]["children"][1]:
        fail("a locked window has no header, and names no page")

def test_a_dashboard_has_the_page_and_no_hand_drawn_one():
    tabs = {"tabs": [{"id": "1", "kind": "dashboard", "title": "d", "url": "http://a.test/", "profile": "d"}], "selected": "1"}
    if [n["key"] for n in frame(dict(_TEST_STATE, tabs = tabs))["view"]["children"]] != ["header", "dashboard"]:
        fail("the dashboard's page fills the window under the header")

def test_keys_count_the_tabs_as_they_are_shown():
    tabs = [{"id": "1", "kind": "dashboard", "title": "d"}, {"id": "2", "kind": "ai", "ai": "ada", "title": "ada"}]
    state = dict(_TEST_STATE, tabs = {"tabs": tabs, "selected": "1"})
    layer = {"tab_groups": [{"id": "ais", "types": ["ai"]}], "window_keys": {"Command+1": "tab_1"}}
    if event(state, {"kind": "key", "chord": "Command+1", "repeat": False}, layer) != [{"do": "select_tab", "id": "2"}]:
        fail("the first tab is the first one shown")

def test_events_reach_their_part():
    if event(_TEST_STATE, {"kind": "tab_clicked", "strip": "ai_tabs", "id": "1"}) != [{"do": "open_session_menu"}]:
        fail("a click on the selected tab opens its session menu")
    if event(_TEST_STATE, {"kind": "key", "chord": "A", "repeat": False}) != []:
        fail("a key nothing binds asks for nothing")
