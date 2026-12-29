"""The transcript: the panel an AI's conversation stands in, what each kind of entry looks like, which entries show, and
what stands under them.

The window composes view(state, layer), the find bar and the transcript's one node, and event(). The engine draws and
lays out the entries by themselves (app/window_prax/elements/transcript.h names every field of the node): entry_look(kind,
facts, layer) is asked once for each kind and layer, never for an entry and never for a frame, so a change here is on
the screen at the next frame however long the conversation is.

v1.0.80 is the specification: src/view.cpp transcript(), declareItem() and the records of its parts, with the settings of
policy/rules/config.json (window_config.star). Lengths are logical px at the text scale `scale`.
"""

load("scripts/views/secret_words.star", "notice_text")
load("scripts/views/window_config.star", "client_config")
load("scripts/views/window_find.star", "find_bar", "motion", find_event = "event")
load("scripts/views/window_reply.star", "PROMPT_PADDING_X", "REPLY_WIDTH", "reply_look")
load("scripts/views/window_scanner.star", "V1_TRANSCRIPT_STYLE", "scanner")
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

def _room_over_caret(config, scale):
    """The room over the caret in the prompt, which the state's lights keep to the text over them."""
    prompt = config["prompt_style"]
    room = max(0, (prompt.get("height", PROMPT_HEIGHT) - prompt.get("caret_height", CARET_HEIGHT)) / 2)
    return max(0, room + prompt.get("caret_offset_y", 0)) * scale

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
            # One spacing round images: the one the row over the prompt keeps.
            image_gap = ui["footer_padding"] * scale,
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

def grouped(n):
    """A whole number with a comma between each three digits: 1048576 is 1,048,576."""
    digits = str(n)
    out = ""
    for i in range(len(digits)):
        out += ("," if i and (len(digits) - i) % 3 == 0 else "") + digits[i]
    return out

def foot(state, layer = {}, scale = 1):
    """What stands under the entries and is none, top to bottom: what the server says of the session, what the
    window says itself (why a prompt was not sent), that an image was not copied,
    why a sign-in failed, how much was cut from a paste or a quote, and "Out of credits" while it is so."""
    config = client_config(layer)
    session = state.get("session", {})
    nodes = []
    notice = state.get("secrets", {}).get("notices", {}).get(session.get("id", ""))
    image, cut = session.get("image_not_copied", ""), session.get("cut")
    for name, text in [
        ("problem", session.get("problem", "")),
        ("said", session.get("said", "")),
        ("image_not_copied", say(config, "image_copy_failed", image = image) if image else ""),
        ("sign_in", notice_text(notice, session.get("device_code", "")) if notice else ""),
        ("cut", say(config, "cut_prompt", omitted = grouped(cut["omitted"]), given = grouped(cut["given"])) if cut else ""),
    ]:
        if text:
            nodes.append({"kind": "bubble", "key": name, "look": entry_look("notice", {}, layer, scale), "text": text})
    credits = session.get("credits")
    if credits:
        lines = [{"text": say(config, "credits_out")}]
        for text in [credits.get("email", "") or credits.get("label", "") or credits.get("account", ""), resets_line(credits.get("resets"), config)]:
            if text:
                lines.append({"text": text, "role": "body"})
        nodes.append({"kind": "bubble", "key": "credits", "look": entry_look("credits", {}, layer, scale), "lines": lines})
    return nodes

# ---- The state's lights, and the goal ---------------------------------------------------------------------------------

def bar(state, layer = {}, scale = 1):
    """The state's lights on the line of the last text, None for no session (v1: the end of transcript())."""
    config = client_config(layer)
    style, ui = config["transcript_style"], config["ui_style"]
    panel = _panel(style)
    left = _left_edge(config, scale) if panel else 0
    padding = ui["bubble_padding_x"] * scale
    width = state["window"]["width"] * config["prompt_style"]["width"] / 100
    node = scanner(state, layer, max(0, width - left - (padding if panel else 0)))
    if node == None:
        return None
    below = _caret_room(config, scale)
    above = _room_over_caret(config, scale)
    gap = ui["entry_gap"] * scale
    reach = max(ui["scanner_glow_radius"], ui["cursor_glow_radius"]) * scale * 1.5
    return {
        "node": node,
        "margin_top": above - gap,
        "margin_first": above - (ui["bubble_padding_y"] * scale if panel else 0),
        "margin_broken": ui["cursor_gap"] * scale - gap,
        "margin_bottom": 0 if panel else below,
        # Glows reach past the lamps by at most `glow`, a whole number of px.
        "beside": {"left": left, "right": padding, "bottom": below, "glow": -int(-reach // 1)},
    }

def goal(state, layer = {}, scale = 1):
    """The active goal over the conversation, None for none (v1: goalOverlay). Its outline is the prompt caret's light."""
    text = state.get("session", {}).get("goal", "")
    if not text:
        return None
    config = client_config(layer)
    ui = config["ui_style"]
    style = dict(V1_TRANSCRIPT_STYLE)
    style.update(config["transcript_style"])
    panel_fill = style.get("panel_fill", config["tab_style"]["fill"]) if _panel(style) else config["ui_colors"]["background"]
    top = ui["footer_padding"] * scale
    return {
        "text": text,
        "weight": ui["bold_weight"],
        "ink": style["goal_ink"],
        "fill": style.get("goal_fill", panel_fill),
        "radius": config["prompt_style"]["radius"] * scale,
        "padding": style["goal_padding"] * scale,
        "outline_width": style["goal_outline_width"] * scale,
        "max_width_fraction": style["goal_max_width_fraction"],
        "max_height_fraction": style["goal_max_height_fraction"],
        "top": top,
        "rest": ui["output_border_width"] + top,
        "lamp": {
            "ink": config["prompt_style"]["caret_ink"],
            "still": not style["idle_animations"],
            "battery_idle_seconds": style["battery_animation_idle_seconds"],
            "curve": style["scanner_curve"],
            "motion": style["scanner_motion"],
            "seconds": style["scanner_seconds"],
            "floor": style["scanner_pulse_floor"],
            "dim": ui["scanner_dim_gain"],
            "peak": max(1, style["scanner_peak"]),
            "glow_radius": ui["scanner_glow_radius"] * scale,
            "glow_strength": ui["scanner_glow_strength"],
        },
    }

def sent_flash(state, layer = {}):
    """How a message just sent lights up as it becomes an entry; None while the settings give it no light of its own."""
    style = client_config(layer)["transcript_style"]
    if style["person_flash_peak"] <= 1:
        return None
    return {"peak": style["person_flash_peak"], "seconds": style["person_flash_seconds"],
            # A command is no message.
            "sending": [text for text in state.get("prompt", {}).get("sending", []) if not text.startswith("/")]}

# ---- The view -------------------------------------------------------------------------------------------------------

def shows(state):
    """Whether the selected tab is a conversation the transcript draws."""
    return bool(state.get("session", {}).get("id", ""))

def transcript_node(state, layer = {}, scale = 1, under = []):
    """The conversation; `under`, what the person said that is no entry yet, stands under its entries on their side."""
    config = client_config(layer)
    session = state["session"]
    node = {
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
        "children": foot(state, layer, scale),
        "waiting": under,
    }
    for name, part in [("bar", bar(state, layer, scale)), ("goal", goal(state, layer, scale)), ("flash", sent_flash(state, layer))]:
        if part != None:
            node[name] = part
    return node

def view(state, layer = {}, under = []):
    """The find bar, while it is open, and the conversation under it."""
    return find_bar(state, layer) + [transcript_node(state, layer, under = under)]

def event(state, event, layer = {}):
    """The transcript's keys and the find bar's, while it shows."""
    return find_event(state, event, layer) if shows(state) else []

# ---- Tests ----------------------------------------------------------------------------------------------------------

# These run whenever a script is edited, and an edit one of them fails is refused. So they read no shipped colour, word or
# size: v1.0.80's own values are held by app/window_prax/tests/transcript_test.cpp.

_STATE = {
    "window": {"width": 1000, "height": 780, "platform": "linux"},
    "session": {"id": "7", "ai": "ada", "hide": True},
}

def test_the_lights_and_the_goal_are_the_states():
    node = transcript_node(_STATE)
    if "bar" in node or "goal" in node:
        fail("no session's state, no lights; no goal, no outline")
    state = dict(_STATE, cursor = {"session": "7", "look": "grey", "agents": 1, "nudges": 0, "others": []},
                 session = dict(_STATE["session"], goal = "ship it"))
    node = transcript_node(state, under = [{"kind": "bubble"}])
    if node["bar"]["node"]["session"] != "7" or node["goal"]["text"] != "ship it" or len(node["waiting"]) != 1:
        fail("the lights, the goal and the person's words")
    if "bar" not in transcript_node(state, {"transcript_style": {"conversation_panel": False}}):
        fail("lights without a panel")

def test_every_kind_has_a_look():
    node = transcript_node(_STATE)
    if sorted(node["looks"]) != sorted(ENTRY_KINDS):
        fail("a look for each kind of entry")
    entry_look("credits")

def test_settings_that_are_clamped_or_absent():
    if entry_look("tool", {}, {"transcript_style": {"work_lines": 1000}})["lines"] > MOST_WORK_LINES:
        fail("a work group has a most")
    if transcript_node(_STATE, {"transcript_style": {"conversation_panel": False}})["column"]["panel"]:
        fail("the panel is a setting")

def test_the_foot_says_what_the_state_does():
    if foot(_STATE) != []:
        fail("nothing stands under the entries when there is nothing to say")
    state = dict(_STATE, session = dict(_STATE["session"], problem = "Not sent.", credits = {"account": "ada@example.com"}))
    said = [node.get("text", "") for node in foot(state)]
    said += [line["text"] for node in foot(state) for line in node.get("lines", [])]
    if "Not sent." not in said or "ada@example.com" not in said:
        fail("the foot: %s" % said)

def test_the_credits_name_their_account():
    """By its email, else its label, else its name (v1 Hub::creditsAccountText)."""
    for credits, want in [
        ({"account": "main", "email": "ada@example.com", "label": "Work"}, "ada@example.com"),
        ({"account": "main", "email": "", "label": "Work"}, "Work"),
        ({"account": "main", "email": "", "label": ""}, "main"),
    ]:
        state = dict(_STATE, session = dict(_STATE["session"], credits = credits))
        if [line["text"] for line in foot(state)[0]["lines"]][1:] != [want]:
            fail("the credits' account: " + want)

def test_a_sign_ins_notice_stands_in_its_own_tab():
    notice = {"code": "device-code", "account": "acct-a", "provider": "grok", "detail": ""}
    state = dict(_STATE, session = dict(_STATE["session"], id = "7", device_code = "WXYZ-1234"), secrets = {"notices": {"7": notice}})
    if not [n for n in foot(state) if n["key"] == "sign_in" and "WXYZ-1234" in n["text"]]:
        fail("the notice of the session that shows: %s" % foot(state))
    if foot(dict(state, secrets = {"notices": {"8": notice}})) != []:
        fail("another tab's notice does not show here")

def test_a_reset_time_is_local_and_twelve_hour():
    layer = {"ui_text": {"credits_resets_at": "{hour12}:{minute} {ampm}"}, "clock": {"am": "a", "pm": "p"}}
    for hour, want in [(0, "12:05 a"), (12, "12:05 p"), (16, "4:05 p")]:
        at = {"weekday": 1, "day": 1, "month": 11, "year": 2025, "hour": hour, "minute": 5}
        if resets_line(at, client_config(layer)) != want:
            fail("a reset: " + resets_line(at, client_config(layer)))

def test_hide_mode_is_the_states():
    if not transcript_node(_STATE)["hide"] or transcript_node(dict(_STATE, session = {"id": "7", "hide": False}))["hide"]:
        fail("hide mode comes from the window")
