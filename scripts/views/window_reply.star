"""How the text of a message looks: Markdown, code, tables, quotes, lists, links and images, in every bubble.

reply_look(layer, kind) is the look of one kind of bubble ("ai", "person", "notice" or "bus"): every colour, length and
word the engine draws its text with (app/window_prax/elements/reply_look.h, which names each field). The engine holds none
of its own, so a change here or in the settings layer is drawn on the next frame, with no restart.

v1.0.80 is the specification: src/view.cpp message() and what it calls, with the settings of policy/rules/config.json
(window_config.star). Lengths are logical px, at the text scale `scale`.
"""

load("scripts/views/reply_images.star", "REFUSALS")
load("scripts/views/window_config.star", "client_config")
load("scripts/views/window_words.star", "words")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# What v1.0.80 kept in code (src/window_app.h PromptStyle and TranscriptStyle, src/style.h, src/view.cpp,
# src/reply_images.h, policy/rules/client/window.star), each a setting's default where v1 has the setting.
PROMPT_PADDING_X = 22.4              # prompt_style.padding_x
PROMPT_SELECTION = "#3d5a80"         # prompt_style.selection
REPLY_WIDTH = 100 / 1.5              # transcript_style.reply_width: two thirds of the column
REPLY_MEASURE = 160                  # transcript_style.reply_measure: characters, each half the body's size wide
CHARACTER_EM = 0.5
CODE_HANGING_EM = 2                  # a wrapped code line's next lines
IMAGES_A_REPLY = 8
IMAGE_MAX_HEIGHT = 480
IMAGE_CORNER_SHARE = 0.25            # an image's corner is at most this much of its shorter side
QUOTE_OPEN = "\u201c"               # quote_style.show_marks
QUOTE_CLOSE = "\u201d"
STRONG_WEIGHT = 700                  # message_card.email_weight

def _hex_byte(n):
    digits = "0123456789abcdef"
    n = max(0, min(255, int(n)))
    return digits[n // 16] + digits[n % 16]

def _faded(color, opacity):
    """#rrggbb at `opacity`, as #rrggbbaa."""
    return color[:7] + _hex_byte(opacity * 255 + 0.5)

def reply_types(layer = {}, scale = 1):
    """The kit's text roles a message is set in, for the theme's "types" (v1: src/view.cpp windowTheme)."""
    config = client_config(layer)
    ui = config["ui_style"]
    size, pitch = ui["body_size"], ui["line_pitch"]
    strong = int(config.get("message_card", {}).get("email_weight", STRONG_WEIGHT))

    def role(size, line_height, weight = ui["normal_weight"], mono = False, italic = False):
        return {"size": size * scale, "line_height": line_height * scale, "weight": weight, "mono": mono,
                "italic": italic, "letter_spacing": ui["letter_spacing"]}

    title, heading = ui["title_scale"], ui["heading_scale"]
    return {
        "body": role(size, pitch),
        "body_italic": role(size, pitch, italic = True),
        "strong": role(size, pitch, strong),
        "title": role(title * size, title * pitch, ui["heading_weight"]),
        "heading": role(heading * size, heading * pitch, ui["heading_weight"]),
        "body_small": role(ui["label_size"], ui["small_line_height"] * ui["label_size"]),
        "meta": role(ui["meta_size"], ui["meta_line_height"] * ui["meta_size"]),
        "mono": role(ui["tool_size"], ui["tool_pitch"], mono = True),
    }

def reply_look(layer = {}, kind = "ai", scale = 1):
    """The look of the text of a bubble of `kind`."""
    config = client_config(layer)
    ui = config["ui_style"]
    style = config["transcript_style"]
    prompt = config["prompt_style"]
    quote = config["quote_style"]
    colors = config["ui_colors"]
    text = words(config)
    reply = kind == "ai"
    body = ui["body_size"] * scale
    pitch = ui["line_pitch"] * scale
    link = style.get("link_ink", config["tab_style"]["selected_fill"])
    ink = {"ai": style["ink"], "person": style["person_ink"], "notice": style["notice_ink"], "bus": style["bus_ink"]}[kind]
    padding_x = prompt.get("padding_x", PROMPT_PADDING_X) * scale

    # Everything of the panel is on one left edge, the prompt text's (v1: leftEdgeInset).
    inset = ui["prompt_border_width"] + padding_x + ui["bubble_padding_x"] * scale if style.get("conversation_panel", True) else 0
    bar = max(1, quote["outline_width"] * scale)
    quote_line = body * ui["quote_line_pitch"]
    selected = _faded(prompt.get("selection", PROMPT_SELECTION), ui["transcript_selection_opacity"])
    marks = quote["show_marks"] == True
    out = {
        "markdown": style.get("markdown", True),
        "keep_breaks": not reply,
        "headings_as_text": kind == "person" and style["person_headings"] == "as_prompt",
        "bold": kind == "person" and style["person_bold"] == True,
        "prose": reply,
        "images": reply,
        "ink": ink,
        # A message from another AI is in one ink throughout.
        "link_ink": ink if kind == "bus" else link,
        "code_ink": ink if kind == "bus" else style.get("code_ink", ink),
        "width_percent": style.get("reply_width", REPLY_WIDTH),
        "measure": max(1, style.get("reply_measure", REPLY_MEASURE)) * CHARACTER_EM * body,
        "column_inset": inset,
        "paragraph_gap": pitch,
        "heading_gap": style["heading_gap_lines"] * pitch,
        "lead_gap": style["lead_gap_lines"] * pitch,
        "item_gap": style["list_item_gap_lines"] * pitch,
        "list_column": ui["list_column_em"] * body,
        "list_gap": style["list_gap_em"] * body,
        "code": {
            "chip": style["code_background"],
            "fill": style["code_fill"],
            "padding": style["code_padding"] * scale,
            "radius": style["code_radius"] * scale,
            "size_offset": style["code_size_offset"] * scale,
            "line_height": ui["code_line_height"],
            "hanging": CODE_HANGING_EM * body,
        },
        "quote": {
            "bar": link,
            "ink": _faded(prompt["ink"], ui["prompt_markup_opacity"]),
            "width": bar,
            "gap": max(bar, (padding_x - bar) / 2),
            "line_height": quote_line,
            "margin": ui["bubble_padding_y"] * scale,
            # In a person's bubble a quote stands as far from the bubble's edge as a line of the body does.
            "edge": max(0, (pitch - quote_line) / 2) if kind == "person" else 0,
            "open": QUOTE_OPEN if marks else "",
            "close": QUOTE_CLOSE if marks else "",
        },
        "table": {
            "ink": style["ink"],
            "link_ink": link,
            "border": prompt["border"],
            "border_width": ui["output_border_width"] * scale,
            "header_fill": style["code_fill"],
            "padding_x": style["caption_padding_x"] * scale,
            "padding_y": style["caption_padding_y"] * scale,
            "radius": ui["table_corner_radius"] * scale,
            "highlight_ink": colors["table_highlight_ink"],
            # The working blue: the busy cursor's bright end.
            "highlight_fill": "oklch(%s %s %s)" % (ui["cursor_busy_bright_lightness"], ui["cursor_busy_bright_chroma"],
                                                   ui["cursor_busy_bright_hue"]),
            "highlight_radius": ui["table_highlight_radius"] * scale,
            "highlight_padding": ui["table_highlight_padding"] * scale,
        },
        "image": {
            "most": IMAGES_A_REPLY,
            "max_height": IMAGE_MAX_HEIGHT * scale,
            "radius": style["radius"] * scale,
            "corner_share": IMAGE_CORNER_SHARE,
            "waiting_ink": style["status_ink"],
            "notice_ink": style["notice_ink"],
            "selected": selected,
            "flash": colors["image_copy_flash"],
            "named": text["image_named"],
            "more": text["image_more"],
            "no_session": text["image_no_session"],
            "waiting": text["image_waiting"],
            "not_shown": text["image_not_shown"],
            "undecodable": text["image_undecodable"],
            "refusals": REFUSALS,
        },
        "glyph": {
            "peak": style["glyph_peak"],
            "seconds": style["glyph_seconds"],
            "stagger": style["glyph_stagger"],
            "spacing": ui["glyph_birth_spacing"],
        },
    }
    return out

def event(state, event, layer = {}):
    """A link pressed and let go opens (v1: src/chat_selection.cpp)."""
    if event.get("kind") == "link":
        return [{"do": "open_link", "url": event["url"]}]
    return []

def _near(a, b):
    return abs(a - b) < 0.001

def test_the_shipped_look_is_v1s():
    look = reply_look()
    if look["ink"] != "#ffffff" or look["link_ink"] != "#86c5ff" or look["measure"] != 2240:
        fail("the AI's text: %s %s %s" % (look["ink"], look["link_ink"], look["measure"]))
    if not _near(look["width_percent"], 66.666667) or not _near(look["column_inset"], 1 + 22.4 + 29.96):
        fail("two thirds of the column, less the panel's padding: %s %s" % (look["width_percent"], look["column_inset"]))
    if not _near(look["quote"]["gap"], 9.7) or look["quote"]["ink"] != "#f3f3f380" or look["quote"]["edge"] != 0:
        fail("a quote's bar and text: %s" % look["quote"])
    if look["table"]["highlight_fill"] != "oklch(0.86 0.1 235)":
        fail("a highlighted cell is the working blue: " + look["table"]["highlight_fill"])

def test_each_kind_has_its_own_look():
    bus = reply_look({}, "bus")
    if bus["ink"] != "#86c5ff" or bus["link_ink"] != bus["ink"] or bus["prose"] or not bus["keep_breaks"]:
        fail("another AI's message is in one ink and keeps its line ends")
    person = reply_look({}, "person")
    if not person["headings_as_text"] or person["images"] or not _near(person["quote"]["edge"], 3.08):
        fail("a person's headings show as they typed them, and a quote stands off the bubble's edge")

def test_the_layer_changes_the_look():
    look = reply_look({"transcript_style": {"ink": "#123456", "list_gap_em": 1}, "quote_style": {"show_marks": True}}, "ai", 2)
    if look["ink"] != "#123456" or look["list_gap"] != 56 or look["quote"]["open"] != QUOTE_OPEN or look["code"]["padding"] != 12:
        fail("the layer's values, at the text scale")
    types = reply_types({"ui_style": {"body_size": 20}}, 2)
    if types["body"]["size"] != 40 or types["title"]["size"] != 54:
        fail("the text roles follow the body's size and the scale: %s" % types["title"])

def test_a_link_opens():
    if event({}, {"kind": "link", "url": "https://example.com/"}) != [{"do": "open_link", "url": "https://example.com/"}]:
        fail("a pressed link opens")
