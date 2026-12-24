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

load("scripts/views/window_rules.star", rules_event = "event")
load("scripts/views/window_tabs.star", "in_groups", "kit_theme", "window_panel", tabs_event = "event", tabs_view = "view", tabs_with_error = "with_error")

load("scripts/views/window_terminal.star", "selected_terminal", close_terminal = "close", terminal_event = "event", terminal_view = "view")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# What is not ported yet is still drawn by hand: this node shows it, in the room the ported parts leave.
HAND_DRAWN = {"kind": "legacy", "key": "page", "flex": "fill", "min_height": 0}

# The parts' event functions, asked in this order until one answers.
_EVENTS = [terminal_event, tabs_event, rules_event]

def frame(state, layer = {}):
    """The kit theme and the tree of the whole window."""
    if state["lock"]["locked"]:
        # The lock screen is drawn by hand still, over the whole window.
        return {"theme": kit_theme(layer), "view": window_panel([HAND_DRAWN])}
    if state["modal"]["covers"]:
        # So are the dialogs. The terminals stay in the tree, unshown, for their scrollback and what is selected in them.
        hidden = [dict(n, shown = False, focus = False) for n in terminal_view(state, layer) if n["kind"] == "terminal"]
        return {"theme": kit_theme(layer), "view": window_panel(hidden + [HAND_DRAWN])}
    # A terminal's tab is the terminal alone, with no prompt; the hand-drawn page is every other tab's. The terminals that
    # do not show stay in the tree, so that each keeps its place in its scrollback.
    page = [] if selected_terminal(state) != None else [HAND_DRAWN]
    return {"theme": kit_theme(layer), "view": window_panel(tabs_view(in_groups(state, layer), layer) + terminal_view(state, layer) + page)}

def event(state, event, layer = {}):
    """The actions an event asks for, [] for none."""
    state = in_groups(state, layer)   # the tabs in the order the person sees, for the keys that count them
    for of_part in _EVENTS:
        actions = of_part(state, event, layer)
        if actions == [{"do": "close_tab"}]:
            return close_terminal(state, layer)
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

def test_a_terminal_takes_the_page():
    state = dict(_TEST_STATE)
    state["tabs"] = {"tabs": _TEST_STATE["tabs"]["tabs"] + [{"id": "9", "kind": "terminal", "title": ""}], "selected": "9"}
    if [n["key"] for n in frame(state)["view"]["children"]] != ["header", "terminal_9"]:
        fail("a terminal's tab has no page and no prompt")
    state["tabs"]["selected"] = "1"
    nodes = frame(state)["view"]["children"]
    if [n["key"] for n in nodes] != ["header", "terminal_9", "page"] or nodes[1]["shown"]:
        fail("a terminal that does not show keeps its node")
    # The keys are v1's, and a layer's: Command is Alt where there is no Command key (window_config.star normal_chord).
    mac = dict(state, window = dict(state["window"], platform = "macos"))
    on = dict(mac, tabs = dict(mac["tabs"], selected = "9"))
    for of, chord, repeat, layer, want in [
        (mac, "Command+T", False, {}, [{"do": "open_terminal"}]), (mac, "Command+T", True, {}, [{"do": "none"}]),
        (mac, "Command+Shift+T", False, {}, [{"do": "reopen_terminal"}]), (on, "Command+Shift+T", True, {}, [{"do": "none"}]),
        (on, "Command+W", True, {}, [{"do": "none"}]), (mac, "Command+W", False, {}, []),
        (on, "Command+J", False, {"window_keys": {"Command+J": "open_terminal"}}, [{"do": "open_terminal"}]),
    ]:
        if event(of, {"kind": "key", "chord": chord, "repeat": repeat}, layer) != want:
            fail(chord + ": " + str(event(of, {"kind": "key", "chord": chord, "repeat": repeat}, layer)))
    if event(on, {"kind": "key", "chord": "Command+W", "repeat": False})[-1]["do"] != "close_terminal":
        fail("Command-W closes the terminal in front")

def test_a_dialog_keeps_the_terminals():
    state = dict(_TEST_STATE)
    state["tabs"] = {"tabs": [{"id": "9", "kind": "terminal", "title": ""}], "selected": "9"}
    state["modal"] = {"open": "secret", "covers": True}
    nodes = frame(state)["view"]["children"]
    if [(n["key"], n.get("shown")) for n in nodes] != [("terminal_9", False), ("page", None)]:
        fail("a dialog over the window leaves each terminal its place, unshown")

def test_a_locked_window_names_nothing():
    locked = {"window": _TEST_STATE["window"], "lock": {"locked": True}, "link": {"ready": True}}
    if [n["key"] for n in frame(locked)["view"]["children"]] != ["page"]:
        fail("a locked window has no header")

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
