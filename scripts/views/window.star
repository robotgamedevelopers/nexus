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
load("scripts/views/window_rules.star", rules_event = "event")
load("scripts/views/window_transcript.star", transcript_event = "event", transcript_shows = "shows", transcript_view = "view")
load("scripts/views/window_tabs.star", "kit_theme", "window_panel", tabs_event = "event", tabs_view = "view", tabs_with_error = "with_error")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# What is not ported yet is still drawn by hand: this node shows it, in the room the ported parts leave.
HAND_DRAWN = {"kind": "legacy", "key": "page", "flex": "fill", "min_height": 0}

# The parts' event functions, asked in this order until one answers.
_EVENTS = [tabs_event, reply_event, transcript_event, prompt_event, rules_event]

def _theme(layer):
    theme = kit_theme(layer)
    theme["types"].update(reply_types(layer))
    return theme

def _transcript_shows(state):
    """Whether the conversation and the prompt are drawn here: a tab with one, and no menu of the hand-drawn window's over
    it."""
    return transcript_shows(state) and not state.get("menu", {}).get("open")

def _page(state, layer):
    """What is under the header: the conversation, what the person said that is not in it yet, and the prompt."""
    if not _transcript_shows(state):
        return [HAND_DRAWN]
    return transcript_view(state, layer, prompt_bubbles(state, layer)) + prompt_view(state, layer)

def frame(state, layer = {}):
    """The kit theme and the tree of the whole window, and whether a PC keyboard's text fields edit as a Mac's."""
    covered = state["lock"]["locked"] or state["modal"]["covers"]
    # The lock screen and the dialogs are drawn by hand still, over the whole window.
    nodes = [HAND_DRAWN] if covered else tabs_view(state, layer) + _page(state, layer)
    return {"theme": _theme(layer), "view": window_panel(nodes), "mac_mode": mac_mode(client_config(layer))}

def event(state, event, layer = {}):
    """The actions an event asks for, [] for none."""
    for of_part in _EVENTS:
        if of_part == transcript_event and not _transcript_shows(state):
            continue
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

def test_a_conversation_stands_over_the_prompt():
    state = dict(_TEST_STATE, session = {"id": "7", "ai": "ada"}, prompt = {"empty": True, "focused": True, "held": "wait"})
    nodes = frame(state)["view"]["children"]
    if [n["key"] for n in nodes] != ["header", "transcript", "footer"] or nodes[2]["children"][0]["kind"] != "prompt":
        fail("the conversation, and the prompt under it")
    if nodes[1]["children"][-1]["text"] != "wait":
        fail("what is held stands under the conversation's last entry")
    if [n["key"] for n in frame(dict(state, menu = {"open": "session"}))["view"]["children"]] != ["header", "page"]:
        fail("a menu drawn by hand has the page to itself")

def test_a_locked_window_names_nothing():
    locked = {"window": _TEST_STATE["window"], "lock": {"locked": True}, "link": {"ready": True}}
    if [n["key"] for n in frame(locked)["view"]["children"]] != ["page"]:
        fail("a locked window has no header")

def test_events_reach_their_part():
    if event(_TEST_STATE, {"kind": "tab_clicked", "strip": "ai_tabs", "id": "1"}) != [{"do": "open_session_menu"}]:
        fail("a click on the selected tab opens its session menu")
    if event(_TEST_STATE, {"kind": "key", "chord": "A", "repeat": False}) != []:
        fail("a key nothing binds asks for nothing")
