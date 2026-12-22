"""The window, for the Prax window (app/window_prax): the one module of the game the engine calls by name each frame.

The engine (app/engine/window_band.cpp) calls frame(state, layer) and, when a script failed, with_error(view, error,
layer), and nothing else of the game's. Everything else (which views make the window, their keys, which node is the band
the engine draws over its own window) is decided here and in the modules this one loads (docs/ui-customization.md).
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
