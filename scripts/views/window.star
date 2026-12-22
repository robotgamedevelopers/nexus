"""The window, for the Prax window (app/window_prax): the one module of the game the engine calls by name each frame.

The engine (app/engine/window_band.cpp) calls frame(state, layer), with_error(view, error, layer) when a script failed,
and strip_key(state, key, layer) when Left or Right reaches a strip's end, and nothing else of the game's. Everything
else (which views make the window, their keys, which node is the band the engine draws over its own window) is decided
here and in the modules this one loads (docs/ui-customization.md).
"""

load("scripts/views/window_tabs.star", "kit_theme", "tab_view", tabs_with_error = "with_error")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# The node whose box is the band of the window the Prax window draws, for now: the header (window_tabs.star tab_view).
BAND = "header"

def frame(state, layer = {}):
    """The kit theme, the kit tree, and the key of the band, for the window's own `state` over the settings `layer`."""
    return {"theme": kit_theme(layer), "view": tab_view(state, layer), "band": BAND}

def with_error(view, error, layer = {}):
    """`view`, the last good one, with one line naming a script that failed to compile or to run."""
    return tabs_with_error(view, error, layer)

# Left on a strip's first tab and Right on its last step round to the other end, as the window's tab_navigation binding
# does, unless tab_navigation_wrap is false (v1.0.80: src/view.cpp, the strip's arrows at its ends;
# policy/rules/client/window.star select_tab, tab_navigation_wrap default true). Where the kit stops, the engine asks here.
V1_TAB_NAVIGATION_WRAP = True

def strip_key(state, key, layer = {}):
    """The tab a strip key chooses at the strip's end ({"select": id}), or None for none."""
    wrap = layer.get("tab_navigation_wrap", V1_TAB_NAVIGATION_WRAP) if type(layer) == "dict" else V1_TAB_NAVIGATION_WRAP
    ids = [t["id"] for t in state.get("tabs", [])]
    selected = state.get("selected", "")
    if wrap != True or not ids or selected not in ids:
        return None
    at = ids.index(selected)
    if key == "left" and at == 0:
        return {"select": ids[-1]}
    if key == "right" and at == len(ids) - 1:
        return {"select": ids[0]}
    return None

def test_strip_key_wraps():
    state = {"tabs": [{"id": "1"}, {"id": "2"}, {"id": "3"}], "selected": "1"}
    if strip_key(state, "left") != {"select": "3"}:
        fail("Left on the first tab steps round to the last")
    if strip_key(dict(state, selected = "3"), "right") != {"select": "1"}:
        fail("Right on the last tab steps round to the first")
    if strip_key(state, "left", {"tab_navigation_wrap": False}) != None:
        fail("tab_navigation_wrap false stops at the ends")
    if strip_key(dict(state, selected = "2"), "left") != None:
        fail("a key in the middle is the kit's")
