"""The page of a window with no tab: what it waits for, in the window's own middle (v1.0.80: src/view.cpp transcript() and
connectingMessage). The dashboards and the AIs are the server's, so a window has no tab until its state comes, and none on a
server that lists neither.
"""

load("scripts/views/window_config.star", "client_config")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# ui_text "no_ais" says otherwise. v1 names the server, which this window's state does not.
NO_AIS = "The server has no AIs configured: add one to nexus-config/ais.json in its state directory (docs/accounts.md), then start it again."

CONNECTING_ROLE = "title"   # no text of a conversation is drawn beside it, so the role takes its size

def has_no_tab(state):
    return not state.get("tabs", {}).get("tabs")

def types(layer = {}):
    """The kit's text roles this page has of its own."""
    ui = client_config(layer)["ui_style"]
    size = ui["connecting_text_size"]
    return {CONNECTING_ROLE: {"size": size, "line_height": size * ui["display_line_height"], "weight": ui["heading_weight"], "mono": False}}

def view(state, layer = {}):
    config = client_config(layer)
    link = state.get("link", {})
    if link.get("holds"):
        return []   # the card over the window says it
    if link.get("ready"):
        line = {"text": config["ui_text"].get("no_ais", NO_AIS), "role": "body", "tone": "axis_z", "wrap": "wrap"}
    else:
        line = {"text": config["ui_text"]["connecting_label"], "role": CONNECTING_ROLE, "tone": "axis_y", "ink": config["ui_colors"]["connecting_ink"]}
    return [{"kind": "layer", "key": "no_tabs", "align": "center", "justify": "center",
             "children": [dict(line, kind = "label", key = "no_tabs_line", align = "center")]}]

def test_view():
    def said(link):
        nodes = view({"tabs": {"tabs": []}, "link": link}, {"ui_text": {"no_ais": "none here", "connecting_label": "wait"}})
        return nodes[0]["children"][0]["text"] if nodes else None
    if [said(link) for link in [{"ready": False}, {"ready": True}, {"ready": True, "holds": True}]] != ["wait", "none here", None]:
        fail("it waits, then says there is none, and a lost server's card stands alone")
