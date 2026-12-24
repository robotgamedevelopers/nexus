"""A window whose server is on another machine, before that server has been heard for the first time (v1.0.80
src/view.cpp sprint, connectingMessage). Once it has, a link that is lost is window_cards.star's Disconnected card, and
what the window showed stays.

While an attempt is on its way: one large line in the window's middle. Once one has failed: that the dashboard waits for
its server, and under it which server and why; the window goes on asking by itself.
"""

load("scripts/views/window_config.star", "client_config")

# The link's own line: {host} is the server as the person named it, {reason} what ssh or the server said.
FAILED = "{host}: {reason}"

# v1.0.80 src/board.cpp lookupError_: what a dashboard says before any server has named one.
WAITING = "waiting for nexus-server to say where this dashboard is"

# The kit's role for the large line. It has the line's size only while the line shows (window.star frame).
CONNECTING_ROLE = "display"

def link_types(layer):
    """The large line's size, for the kit's theme."""
    ui = client_config(layer)["ui_style"]
    size = ui["connecting_text_size"]
    return {CONNECTING_ROLE: {"size": size, "line_height": size * ui["display_line_height"], "weight": ui["normal_weight"]}}

def _middle(children):
    return [{"kind": "column", "key": "link", "flex": "fill", "align": "center", "justify": "center", "min_height": 0,
             "children": children}]

def view(state, layer = {}):
    """The page's nodes, [] when the server has been heard, or is this machine's."""
    link = state.get("link", {})
    if link.get("ready", True) or "phase" not in link:
        return []
    config = client_config(layer)
    words = config["ui_text"]
    if not link["problem"]:
        return _middle([{"kind": "label", "key": "connecting", "text": words["connecting_label"], "role": CONNECTING_ROLE,
                         "align": "center", "wrap": "wrap", "ink": config["ui_colors"]["connecting_ink"]}])
    return _middle([
        {"kind": "label", "key": "no_dashboard", "text": WAITING, "role": "body", "tone": "axis_y",
         "align": "center", "wrap": "wrap"},
        {"kind": "label", "key": "link_failed", "text": FAILED.format(host = link["host"], reason = link["problem"]),
         "role": "body_small", "tone": "axis_z", "align": "center", "wrap": "wrap", "max_width_percent": 90,
         "margin_top": config["ui_style"]["body_size"]},
    ])

def test_only_before_the_first_state():
    if view({"link": {"ready": False}}) or view({"link": {"ready": True, "phase": "failed", "host": "studio", "problem": "x"}}):
        fail("core's own server, and one heard before, show nothing here")

def test_connecting_and_failed():
    text = lambda nodes: [n["text"] for n in nodes[0]["children"]]
    waiting = {"link": {"ready": False, "phase": "connecting", "host": "studio", "problem": ""}}
    if text(view(waiting)) != ["Connecting to nexus"]:
        fail("the large line")
    failed = {"link": {"ready": False, "phase": "failed", "host": "studio", "problem": "no route"}}
    if text(view(failed)) != [WAITING, "studio: no route"]:
        fail("why there is no server: " + str(text(view(failed))))
    layer = {"ui_text": {"connecting_label": "One moment"}, "ui_colors": {"connecting_ink": "#ff0000"},
             "ui_style": {"connecting_text_size": 20}}
    line = view(waiting, layer)[0]["children"][0]
    if line["text"] != "One moment" or line["ink"] != "#ff0000" or link_types(layer)[CONNECTING_ROLE]["size"] != 20:
        fail("the person's own words, colour and size: " + str(line))
