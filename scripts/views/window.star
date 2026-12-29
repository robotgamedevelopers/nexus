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

load("scripts/views/window_config.star", "client_config", "mac_mode")
load("scripts/views/window_prompt.star", prompt_bubbles = "bubbles", prompt_event = "event", prompt_view = "view")
load("scripts/views/window_reply.star", "reply_types", reply_event = "event")
load("scripts/views/window_menus.star", menus_event = "event", menus_view = "view")
load("scripts/views/window_link.star", "link_types", link_view = "view")
load("scripts/views/window_cards.star", "lock_view", cards_event = "event", cards_view = "view")
load("scripts/views/window_pickers.star", pickers_event = "event", pickers_view = "view")
load("scripts/views/window_dashboard.star", "shows_page", dashboard_event = "event", dashboard_kept = "KEPT", dashboard_view = "view")
load("scripts/views/window_empty.star", "has_no_tab", empty_types = "types", empty_view = "view")
load("scripts/views/window_vault.star", vault_event = "event", vault_view = "view")
load("scripts/views/window_rules.star", rules_event = "event")
load("scripts/views/window_transcript.star", transcript_event = "event", transcript_shows = "shows", transcript_view = "view")
load("scripts/views/window_tabs.star", "in_groups", "kit_theme", "window_panel", tabs_event = "event", tabs_view = "view", tabs_with_error = "with_error")
load("scripts/views/window_zoom.star", "at_text_scale")

load("scripts/views/window_terminal.star", "selected_terminal", close_terminal = "close", terminal_event = "event", terminal_view = "view")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# What is not ported yet is still drawn by hand: this node shows it, in the room the ported parts leave.
HAND_DRAWN = {"kind": "legacy", "key": "page", "flex": "fill", "min_height": 0}

# The parts' event functions, asked in this order until one answers.
_EVENTS = [vault_event, cards_event, pickers_event, menus_event, terminal_event, tabs_event, reply_event, transcript_event, prompt_event, dashboard_event, rules_event]

def _theme(layer):
    theme = kit_theme(layer)
    theme["types"].update(reply_types(layer))
    return theme

def _transcript_shows(state):
    """Whether the conversation and the prompt are drawn here: a tab with one, and no menu of the hand-drawn window's over
    it (the session menu is not one: window_menus.star)."""
    return transcript_shows(state) and state.get("menu", {}).get("open", "") in ["", "session"]

def _page(state, layer):
    """What is under the header: a dashboard's page; or the conversation, with what the person said that is not in it yet,
    and the prompt. The page of a dashboard that is not selected stays in the tree, out of sight."""
    waiting = link_view(state, layer)
    if waiting:
        return waiting
    if has_no_tab(state):
        return empty_view(state, layer)
    board = dashboard_view(state, layer)
    # Every terminal keeps its node, and with it its place in its scrollback; the selected one's tab is the terminal alone.
    kept = terminal_view(state, layer) + board
    if shows_page(state) or selected_terminal(state) != None:
        return kept
    if not _transcript_shows(state):
        return [HAND_DRAWN] + kept
    return transcript_view(state, layer, prompt_bubbles(state, layer)) + prompt_view(state, layer) + kept

def frame(state, layer = {}):
    """The kit theme and the tree of the whole window, at the person's text scale (window_zoom.star), and whether a PC
    keyboard's text fields edit as a Mac's."""
    layer = at_text_scale(state, layer)
    mac = mac_mode(client_config(layer))
    if state["lock"]["locked"]:
        # The lock's card and nothing else: no tab, no page, no word of a conversation is in the tree. A dashboard goes on running, unnamed.
        return {"theme": _theme(layer), "view": window_panel(lock_view(state, layer) + [dashboard_kept]), "mac_mode": mac}
    state = in_groups(state, layer)
    parts = tabs_view(state, layer) + _page(state, layer) + menus_view(state, layer) + pickers_view(state, layer) + vault_view(state, layer) + cards_view(state, layer)
    theme = _theme(layer)
    if link_view(state, layer):
        theme["types"].update(link_types(layer))
    if has_no_tab(state):
        theme["types"].update(empty_types(layer))
    return {"theme": theme, "view": window_panel(parts), "mac_mode": mac}

def event(state, event, layer = {}):
    """The actions an event asks for, [] for none."""
    state = in_groups(state, layer)   # the tabs in the order the person sees, for the keys that count them
    for of_part in _EVENTS:
        if of_part == transcript_event and not _transcript_shows(state):
            continue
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
    "modal": {"open": ""},
}

def test_frame_shows_the_header_and_the_page():
    keys = [n["key"] for n in frame(_TEST_STATE)["view"]["children"]]
    if keys != ["header", "page", "session_menu"]:
        fail("the window is its header, its page and the menu over them: " + str(keys))

def test_a_window_with_no_tab_has_no_page():
    keys = [n["key"] for n in frame(dict(_TEST_STATE, tabs = {"tabs": [], "selected": ""}))["view"]["children"]]
    if "page" in keys or "no_tabs" not in keys:
        fail("nothing drawn by hand, and a line that says why: " + str(keys))

def test_the_whole_window_takes_the_text_scale():
    layer = {"ui_style": {"zoom_step": 0.5, "zoom_min": 0.5, "zoom_max": 2, "default_zoom_desktop": 1}}
    shown = [frame(dict(_TEST_STATE, text = {"steps": n}), layer) for n in [0, 2]]
    for role in shown[0]["theme"]["types"]:
        if shown[1]["theme"]["types"][role]["size"] != 2 * shown[0]["theme"]["types"][role]["size"]:
            fail("every role of the kit's text is twice as large: " + role)
    rows = [s["view"]["children"][0]["children"][0]["height"] for s in shown]
    if rows[1] <= rows[0]:
        fail("and the header is taller")

def test_a_conversation_stands_over_the_prompt():
    state = dict(_TEST_STATE, session = {"id": "7", "ai": "ada"}, prompt = {"empty": True, "focused": True, "held": "wait"})
    nodes = {n["key"]: n for n in frame(state)["view"]["children"]}
    if "transcript" not in nodes or nodes["footer"]["children"][0]["kind"] != "prompt":
        fail("the conversation, and the prompt under it")
    if nodes["transcript"]["waiting"][-1]["text"] != "wait":
        fail("what is held stands under the conversation's last entry")
    if "transcript" in [n["key"] for n in frame(dict(state, menu = {"open": "account"}))["view"]["children"]]:
        fail("a menu drawn by hand has the page to itself")
    if "transcript" not in [n["key"] for n in frame(dict(state, menu = {"open": "session"}))["view"]["children"]]:
        fail("the session menu lies over the conversation")

def test_a_terminal_takes_the_page():
    state = dict(_TEST_STATE)
    state["tabs"] = {"tabs": _TEST_STATE["tabs"]["tabs"] + [{"id": "9", "kind": "terminal", "title": ""}], "selected": "9"}
    if [n["key"] for n in frame(state)["view"]["children"]] != ["header", "terminal_9", "session_menu"]:
        fail("a terminal's tab has no page and no prompt")
    state["tabs"]["selected"] = "1"
    nodes = frame(state)["view"]["children"]
    if [n["key"] for n in nodes] != ["header", "page", "terminal_9", "session_menu"] or nodes[2]["shown"]:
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

def test_a_card_keeps_the_terminals():
    state = dict(_TEST_STATE)
    state["tabs"] = {"tabs": [{"id": "9", "kind": "terminal", "title": ""}], "selected": "9"}
    for over in [{"modal": {"open": "archive", "session": "tidy up"}}, {"link": {"ready": False, "holds": True}}]:
        nodes = {n["key"]: n for n in frame(dict(state, **over))["view"]["children"]}
        if "terminal_9" not in nodes or nodes["terminal_9"]["focus"]:
            fail("a card over the window leaves each terminal its place, without the keyboard")

def test_a_locked_window_names_nothing():
    locked = {"window": _TEST_STATE["window"], "lock": {"locked": True}, "link": {"ready": True}}
    if [n["key"] for n in frame(locked)["view"]["children"]] != ["lock", "dashboard"] or "url" in frame(locked)["view"]["children"][1]:
        fail("a locked window has its lock's card, and names no page")

def test_a_dashboard_has_the_page_and_no_hand_drawn_one():
    tabs = {"tabs": [{"id": "1", "kind": "dashboard", "title": "d", "url": "http://a.test/", "profile": "d"}], "selected": "1"}
    if [n["key"] for n in frame(dict(_TEST_STATE, tabs = tabs))["view"]["children"]] != ["header", "dashboard", "session_menu"]:
        fail("the dashboard's page fills the window under the header")

def test_keys_count_the_tabs_as_they_are_shown():
    tabs = [{"id": "1", "kind": "dashboard", "title": "d"}, {"id": "2", "kind": "ai", "ai": "ada", "title": "ada"}]
    state = dict(_TEST_STATE, tabs = {"tabs": tabs, "selected": "1"})
    layer = {"tab_groups": [{"id": "ais", "types": ["ai"]}], "window_keys": {"Command+1": "tab_1"}}
    if event(state, {"kind": "key", "chord": "Command+1", "repeat": False}, layer) != [{"do": "select_tab", "id": "2"}]:
        fail("the first tab is the first one shown")

def test_events_reach_their_part():
    if event(_TEST_STATE, {"kind": "tab_chosen", "strip": "ai_tabs", "id": "1"}) != [{"do": "select_tab", "id": "1"}]:
        fail("a tab chosen in the strip is selected")
    if event(_TEST_STATE, {"kind": "menu_picked", "menu": "session_menu", "row": "7"}) != [{"do": "select_session", "id": "7"}]:
        fail("a row picked in the menu is shown")
    if event(_TEST_STATE, {"kind": "key", "chord": "A", "repeat": False}) != []:
        fail("a key nothing binds asks for nothing")
