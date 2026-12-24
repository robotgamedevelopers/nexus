"""The transcript: the panel an AI's conversation stands in, what each kind of entry looks like, which entries show, and
what stands under them.

The window composes view(state, layer), the find bar and the transcript's one node, and event(). The engine draws and
lays out the entries by themselves (app/window_prax/elements/transcript.h names every field of the node): entry_look(kind,
facts, layer) is asked once for each kind and layer, never for an entry and never for a frame, so a change here is on
the screen at the next frame however long the conversation is.

v1.0.80 is the specification: src/view.cpp transcript(), declareItem() and the records of its parts, with the settings of
policy/rules/config.json (window_config.star). Lengths are logical px at the text scale `scale`.
"""

load("scripts/views/window_config.star", "client_config")
load("scripts/views/window_find.star", "find_bar", "motion", find_event = "event")
load("scripts/views/window_reply.star", "PROMPT_PADDING_X", "REPLY_WIDTH", "reply_look")
load("scripts/views/window_words.star", "say", "words")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# The kinds of bubble: an entry's, and the ones that stand under the entries.
ENTRY_KINDS = ["ai", "person", "notice", "bus", "tool", "switch", "compaction"]

# What v1.0.80 kept in code (src/window_app.h, src/style.h), each the default of a setting of the same name.
PROMPT_HEIGHT = 81.2                 # prompt_style.height
CARET_HEIGHT = 28                    # prompt_style.caret_height
MARKED_ROLE = "strong"               # a switch's, a compaction's and "Out of credits"' one line
BUS_LABEL_ROLE = "meta"
TOOL_ROLE = "mono"
MOST_WORK_LINES = 20

# The words of a data card (src/view.cpp costReportBlocks and message()). The names a harness's cost report gives its
# lines are matched by the engine; these are what shows in their place.
CARD_WORDS = {
    "usage": "Usage",
    "api_rate": "Using API Rate",
    "cost": "Session usage",
    "by_model": "Usage by model",
    "api_time": "API time",
    "elapsed": "Elapsed time",
    "code_changes": "Code changes",
    "price_gap": "  \u00b7  ",
    "value_gap": "   ",
}

def _faded(color, opacity):
    digits = "0123456789abcdef"
    n = max(0, min(255, int(opacity * 255 + 0.5)))
    return color[:7] + digits[n // 16] + digits[n % 16]

def _panel(style):
    return style.get("conversation_panel", True)

def _left_edge(config, scale):
    """The one left edge of the panel and of the prompt's text (v1: leftEdgeInset)."""
    return config["ui_style"]["prompt_border_width"] + config["prompt_style"].get("padding_x", PROMPT_PADDING_X) * scale

def _caret_room(config, scale):
    """The room under and to the right of the newest thing in the panel: the caret's in the prompt (v1: caretInset)."""
    prompt = config["prompt_style"]
    room = max(0, (prompt.get("height", PROMPT_HEIGHT) - prompt.get("caret_height", CARET_HEIGHT)) / 2)
    return max(0, room - prompt.get("caret_offset_y", 0)) * scale

# ---- The looks ------------------------------------------------------------------------------------------------------

def entry_look(kind, facts = {}, layer = {}, scale = 1):
    """What a bubble of `kind` looks like. `facts` is what the kind alone does not say: nothing yet."""
    config = client_config(layer)
    style, ui, colors = config["transcript_style"], config["ui_style"], config["ui_colors"]
    reply_width = style.get("reply_width", REPLY_WIDTH)
    panel = _panel(style)
    # What the panel's own padding takes from the column before a share of it is taken.
    panel_room = _left_edge(config, scale) + ui["bubble_padding_x"] * scale if panel else 0

    # The two shapes: a message's bubble, and the closer one of a caption.
    message = {
        "raised": True,
        "fill": style["fill"],
        "radius": style["radius"] * scale,
        "padding_x": ui["bubble_padding_x"] * scale,
        "padding_y": ui["bubble_padding_y"] * scale,
        "outline_width": style.get("sent_outline_width", 0) * scale,
        "outline_ink": style.get("sent_outline_ink", "#ffffff"),
    }
    caption = {
        "fill": style["fill"],
        "radius": style["radius"] * scale,
        "padding_x": style["caption_padding_x"] * scale,
        "padding_y": style["caption_padding_y"] * scale,
        "max_width_percent": reply_width,
    }

    def marked(fill, outline, ink):
        """A caption that says one thing happened: its one line strong, in its own colours."""
        return dict(caption, fill = fill, outline_width = ui["credits_outline_width"] * scale, outline_ink = outline,
                    ink = ink, role = MARKED_ROLE)

    if kind == "ai":
        return {"text": reply_look(layer, "ai", scale)}
    if kind == "person":
        room = _caret_room(config, scale) if panel else 0
        return dict(
            message,
            side = "end",
            # Its right edge is the caret's, as the prompt under it.
            margin_right = room - ui["bubble_padding_x"] * scale if panel else 0,
            max_width_percent = ui["person_bubble_max_percent"],
            balanced = True,
            room_inset = _left_edge(config, scale) + room if panel else 0,
            inks = style["message_inks"],
            text = reply_look(layer, "person", scale),
        )
    if kind == "bus":
        return dict(
            message,
            max_width_percent = ui["bubble_max_percent"],
            label = words(config)["bus_label"],
            label_role = BUS_LABEL_ROLE,
            ink = style["bus_ink"],
            text = reply_look(layer, "bus", scale),
        )
    if kind == "notice":
        return dict(
            caption,
            ink = style["notice_ink"],
            mark_ink = style["status_ink"],
            show_details = words(config)["show_details"],
            hide_details = words(config)["hide_details"],
            text = reply_look(layer, "notice", scale),
        )
    if kind == "tool":
        link = style.get("link_ink", config["tab_style"]["selected_fill"])
        # A tool's own ink, then the commands' ink; a file read is a link's when neither says.
        inks = dict({"Read": style.get("read_path_ink", link)}, **style["tool_inks"])
        look = dict(
            caption,
            room_inset = panel_room,
            role = TOOL_ROLE,
            ink = style.get("command_ink", style["status_ink"]),
            prompt_ink = style.get("command_ink", style["ink"]),
            gap = style["tool_gap"] * scale,
            lines = max(1, min(MOST_WORK_LINES, int(style["work_lines"]))),
            prompts = style["tool_prompts"],
            previews = style["tool_previews"],
            inks = inks,
            link_ink = link,
            links = style.get("markdown", True),
        )
        if style.get("tool_chevron", False):
            look["chevron"] = {"size": style["tool_chevron_size"] * scale, "gap": style["tool_chevron_gap"] * scale,
                               "ink": style["tool_chevron_ink"]}
        return look
    if kind == "switch":
        return marked(colors["switch_fill"], colors["switch_outline"], colors["switch_ink"])
    if kind == "compaction":
        said = style["compaction"]
        look = marked(said["fill"], said["outline"], said["ink"])
        look["words"] = {name: said[name] for name in ["running", "done", "merging", "closed_all"]}
        return look
    if kind == "credits":
        return marked(colors["credits_fill"], colors["credits_outline"], colors["credits_ink"])
    fail("no bubble of the kind " + kind)

def _column(config, scale):
    """The panel, and the gaps between what stands in it."""
    style, ui, tabs = config["transcript_style"], config["ui_style"], config["tab_style"]
    pitch = ui["line_pitch"] * scale
    out = {
        "panel": _panel(style),
        "width_percent": config["prompt_style"]["width"],
        "gap": ui["entry_gap"] * scale,
        "reply_gap": pitch,
        "item_gap": style["list_item_gap_lines"] * pitch,
        "body_size": ui["body_size"] * scale,
        "tool_pitch": ui["tool_pitch"] * scale,
    }
    if config["ui_flags"]["opaque_history_backdrop"]:
        out["fill"] = config["ui_colors"]["background"]
    if not out["panel"]:
        out["inset_top"] = ui["column_inset"] * scale
        return out
    room = _caret_room(config, scale)
    out.update({
        "fill": style.get("panel_fill", tabs["fill"]),
        "radius": style["radius"] * scale,
        "outline_width": ui["output_border_width"],
        "outline_ink": config["ui_colors"]["output_border"],
        "margin_top": ui["footer_padding"] * scale,
        "flush_top": ui["footer_padding"] * scale,
        "padding_top": ui["bubble_padding_y"] * scale,
        "padding_right": ui["bubble_padding_x"] * scale,
        "padding_bottom": room,
        "padding_left": _left_edge(config, scale),
    })
    return out

def _rules(config):
    """Which entries show. The person's own words, the AI's, answers to a command and account switches always do."""
    style = config["transcript_style"]
    hide = style["hide_mode"]
    return {
        "show_tools": style["show_tools"],
        "show_notices": style["show_notices"],
        "hidden_tool_prefixes": style["hidden_tool_prefixes"],
        "hidden_notice_fragments": style["hidden_notice_fragments"],
        "kinds": hide["kinds"],
        "notice_fragments": hide["notice_fragments"],
        "folds_peer_talk": hide["peer_talk"] == "fold",
    }

def _cards(config, layer, scale):
    """How /usage and /info answers are laid out."""
    style, ui = config["transcript_style"], config["ui_style"]
    pitch = ui["line_pitch"] * scale
    value = reply_look(layer, "notice", scale)
    value["code"] = dict(value["code"], chip = False, padding = 0)
    return {
        "fill": style["fill"],
        "radius": style["radius"] * scale,
        "padding_x": ui["bubble_padding_x"] * scale,
        "padding_y": ui["bubble_padding_y"] * scale,
        "gap": ui["bubble_padding_y"] * scale,
        "ink": style["notice_ink"],
        "usage": {
            "title": CARD_WORDS["usage"],
            "api_rate": CARD_WORDS["api_rate"],
            "column_gap": style["caption_padding_x"] * scale,
        },
        "cost": {
            "title": CARD_WORDS["cost"],
            "by_model": CARD_WORDS["by_model"],
            "api_time": CARD_WORDS["api_time"],
            "elapsed": CARD_WORDS["elapsed"],
            "code_changes": CARD_WORDS["code_changes"],
            "price_gap": CARD_WORDS["price_gap"],
            "value_gap": CARD_WORDS["value_gap"],
        },
        "info": {
            "label_ink": _faded(style["notice_ink"], ui["prompt_markup_opacity"]),
            "label_gap": ui["body_size"] * scale,
            "row_gap": style["list_item_gap_lines"] * pitch,
            "title_gap": style["heading_gap_lines"] * pitch,
            "section_gap": pitch,
            "value": value,
        },
    }

# ---- Under the entries ----------------------------------------------------------------------------------------------

def _two(n):
    return ("0" if n < 10 else "") + str(n)

def resets_line(at, config):
    """When the credits come back, in this machine's time; "" when the harness did not say."""
    if not at:
        return ""
    clock = config["clock"]
    return say(
        config,
        "credits_resets_at",
        weekday = clock["weekdays"][at["weekday"]],
        day = at["day"],
        month = clock["months"][at["month"]],
        year = at["year"],
        hour12 = at["hour"] % 12 or 12,
        hour24 = _two(at["hour"]),
        minute = _two(at["minute"]),
        ampm = clock["am"] if at["hour"] < 12 else clock["pm"],
    )

def foot(state, layer = {}, scale = 1):
    """What stands under the entries and is none, top to bottom: why a prompt was not sent, why a sign-in failed, how
    much was cut from a paste, and "Out of credits" while it is so."""
    config = client_config(layer)
    session = state.get("session", {})
    nodes = []
    for name in ["problem", "sign_in", "cut"]:
        if session.get(name, ""):
            nodes.append({"kind": "bubble", "key": name, "look": entry_look("notice", {}, layer, scale), "text": session[name]})
    credits = session.get("credits")
    if credits:
        lines = [{"text": say(config, "credits_out")}]
        for text in [credits.get("account", ""), resets_line(credits.get("resets"), config)]:
            if text:
                lines.append({"text": text, "role": "body"})
        nodes.append({"kind": "bubble", "key": "credits", "look": entry_look("credits", {}, layer, scale), "lines": lines})
    return nodes

# ---- The view -------------------------------------------------------------------------------------------------------

def shows(state):
    """Whether the selected tab is a conversation the transcript draws."""
    return bool(state.get("session", {}).get("id", ""))

def transcript_node(state, layer = {}, scale = 1, under = []):
    """The conversation; `under` are more nodes to stand under its entries."""
    config = client_config(layer)
    session = state["session"]
    return {
        "kind": "transcript",
        "key": "transcript",
        "session": session["id"],
        "hide": session.get("hide", True),
        "compacting": session.get("compacting", False),
        "link_slop": config["ui_scroll"]["link_slop"],
        "column": _column(config, scale),
        "looks": {kind: entry_look(kind, {}, layer, scale) for kind in ENTRY_KINDS},
        "rules": _rules(config),
        "cards": _cards(config, layer, scale),
        "motion": motion(state, layer),
        "children": foot(state, layer, scale) + under,
    }

def view(state, layer = {}, under = []):
    """The find bar, while it is open, and the conversation under it."""
    return find_bar(state, layer) + [transcript_node(state, layer, under = under)]

def event(state, event, layer = {}):
    """The transcript's keys and the find bar's, while it shows."""
    return find_event(state, event, layer) if shows(state) else []

# ---- Tests ----------------------------------------------------------------------------------------------------------

_STATE = {
    "window": {"width": 1000, "height": 780, "platform": "linux"},
    "session": {"id": "7", "ai": "ada", "hide": True},
}

def _near(a, b):
    return abs(a - b) < 0.001

def test_the_shipped_looks_are_v1s():
    person, notice, bus = entry_look("person"), entry_look("notice"), entry_look("bus")
    if person["side"] != "end" or person["fill"] != "#252525" or person["max_width_percent"] != 50:
        fail("a person's message: %s" % person)
    if not _near(person["margin_right"], 24.6 - 29.96) or not _near(person["room_inset"], 23.4 + 24.6):
        fail("a person's right edge is the caret's: %s %s" % (person["margin_right"], person["room_inset"]))
    if notice["padding_x"] != 14.98 or notice["padding_y"] != 8.4 or notice.get("raised"):
        fail("a notice is a caption: %s" % notice)
    if bus["label"] != "message from {sender}" or bus["ink"] != "#86c5ff" or not _near(bus["max_width_percent"], 66.666667):
        fail("a message from another AI: %s" % bus)
    if entry_look("switch")["fill"] != "#1479b0" or entry_look("compaction")["words"]["running"] != "Compacting\u2026":
        fail("the light blue bubbles")
    if entry_look("credits")["fill"] != "#831a18" or entry_look("credits")["outline_width"] != 1:
        fail("out of credits is dark red with a thin outline")

def test_tool_lines():
    tool = entry_look("tool")
    if tool["lines"] != 3 or tool["previews"]["Read"] != "Read {filename}" or tool["prompts"]["Bash"] != "$ ":
        fail("a work group: %s" % tool)
    if "chevron" in tool or entry_look("tool", {}, {"transcript_style": {"tool_chevron": True}})["chevron"]["size"] != 16:
        fail("the chevron is a setting, shipped off")
    if entry_look("tool", {}, {"transcript_style": {"work_lines": 90}})["lines"] != MOST_WORK_LINES:
        fail("a work group shows at most twenty lines")

def test_the_layer_changes_a_look():
    layer = {"transcript_style": {"fill": "#112233", "bus_ink": "#abcdef"}, "ui_text": {"bus_label": "{sender} says"}}
    if entry_look("person", {}, layer)["fill"] != "#112233" or entry_look("bus", {}, layer)["label"] != "{sender} says":
        fail("a colour and a word of the layer's")

def test_the_panel():
    column = transcript_node(_STATE)["column"]
    if column["fill"] != "#15171b" or column["width_percent"] != 98 or not _near(column["padding_bottom"], 24.6):
        fail("the panel: %s" % column)
    bare = transcript_node(_STATE, {"transcript_style": {"conversation_panel": False}})["column"]
    if bare["panel"] or "fill" in bare or bare["inset_top"] != 16.8:
        fail("no panel: %s" % bare)

def test_the_foot():
    state = dict(_STATE, session = dict(_STATE["session"], problem = "Not sent.", credits = {
        "account": "ada@example.com",
        "resets": {"weekday": 1, "day": 1, "month": 11, "year": 2025, "hour": 4, "minute": 0},
    }))
    nodes = foot(state)
    if [n["key"] for n in nodes] != ["problem", "credits"] or nodes[0]["text"] != "Not sent.":
        fail("the foot: %s" % nodes)
    if [line["text"] for line in nodes[1]["lines"]] != ["Out of credits", "ada@example.com", "Resets at Mon 1 Dec, 4:00 AM"]:
        fail("out of credits: %s" % nodes[1]["lines"])
    if foot(_STATE) != []:
        fail("nothing stands under the entries when there is nothing to say")

def test_hide_mode_is_the_states():
    if not transcript_node(_STATE)["hide"] or transcript_node(dict(_STATE, session = {"id": "7", "hide": False}))["hide"]:
        fail("hide mode comes from the window")
    if transcript_node(_STATE, {"transcript_style": {"hide_mode": {"peer_talk": "fold"}}})["rules"]["folds_peer_talk"] != True:
        fail("peer talk folds when the layer says")
