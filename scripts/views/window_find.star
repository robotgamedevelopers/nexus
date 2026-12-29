"""Moving in the transcript: its scroll keys, the selection and its copy, a double-click's quote, the image menu, and the
find bar (v1.0.80: src/view.cpp findBar, openFind, ScrollTranscript, CopyMessage and routeImageMenu; src/frame_host.cpp's
routing; docs/ui-spec 4.7, 7.21, 8.8 and 8.9).

The window composes three things from here: motion(state, layer), the transcript node's "motion" object, which holds every
colour, word, size and key the engine's half needs (app/window_prax/elements/transcript_motion.cpp); find_bar(state,
layer), the row just above the transcript while the bar is open; and event(state, event, layer).

The person's own scrolling, the wheel or the trackpad, is Prax's and never comes here: nothing in this file can hold it.
"""

load(
    "scripts/views/window_config.star",
    "COPY_MESSAGE_KEYS",
    "FIND_BAR_KEYS",
    "FIND_KEYS",
    "TRANSCRIPT_SCROLL_KEYS",
    "client_config",
    "mac_mode",
    "normal_chord",
    "pc_keys",
    "ui_keys",
)
load("scripts/views/window_words.star", "say")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# The keys that copy what is selected in the transcript, beside ui_keys' copy, whatever that is bound to: Control on a Mac
# too (v1.0.80 src/edit_keys.h outputCopyModifiers). On a PC keyboard it is the one the mode edits with.
MAC_COPY_KEYS = ["Command+C", "Control+C"]

# The menu a right press on a reply's image opens is set in the tabs' text role, as every menu.
MENU_ROLE = "mono_num"

# What is selected is backed by prompt_style.selection, this when no one set it (v1.0.80 src/window_app.h).
SELECTION = "#3d5a80"

# The find bar's own measures (v1.0.80 src/view.cpp findBar).
BAR_GAP = 8
BAR_PADDING = 6
FIELD_WIDTH_PERCENT = 40

# What each sound here is of `sounds` (docs/ui-spec/09-sound.md): a copy of text, a copy of an image, a menu's step.
COPIED_CUE = "copy"
IMAGE_COPIED_CUE = "select"
MENU_STEP_CUE = "step"

_NOTHING = [{"do": "none"}]

def _hex2(n):
    digits = "0123456789abcdef"
    n = max(0, min(255, int(n)))
    return digits[n // 16] + digits[n % 16]

def _faded(color, opacity):
    return color[:7] + _hex2(opacity * 255 + 0.5)

def _platform(state):
    return state.get("window", {}).get("platform", "macos")

def motion(state, layer = {}):
    """The transcript node's "motion" object."""
    config = client_config(layer)
    platform = _platform(state)
    colors, style, flags, menu = config["ui_colors"], config["ui_style"], config["ui_flags"], config["account_menu"]
    asked = state.get("transcript", {})
    find = state.get("find", {})
    keys = ui_keys(config, platform)
    out = {
        "request": {"serial": asked.get("serial", 0), "session": asked.get("session", "0"), "what": asked.get("what", "")},
        "find": {
            "open": find.get("open", False),
            "query": find.get("query", ""),
            # Older entries are still coming: a match among them is brought into view when it arrives.
            "loading": find.get("loading", False),
            "match": colors["find_match"],
            "current": colors["find_current"],
            # What decides which text the transcript shows and how it reads: when it changes, find reads it again.
            "of": str([state.get("session", {}).get("hide"), config["transcript_style"], config["ui_text"]["bus_label"]]),
        },
        "selection": _faded(config.get("prompt_style", {}).get("selection", SELECTION), style["transcript_selection_opacity"]),
        "page_fraction": style["scroll_page_fraction"],
        "copy": {
            "image_words": config["ui_text"]["image_clip_text"],
            "rich": flags["image_copy_rich"],
            "quote_images": flags["image_quote"],
        },
        "flash": {
            "seconds": style["image_copy_flash_ms"] / 1000.0,
            "opacity": style["image_copy_flash_opacity"],
        },
    }
    # An open image menu has every key, so it goes while a card or another menu is open: what is typed there is theirs.
    covered = state.get("modal", {}).get("open", "") or state.get("menu", {}).get("open", "")
    if flags["image_copy"] and not covered:
        out["image_menu"] = {
            "text": say(config, "image_copy"),
            "role": MENU_ROLE,
            "fill": menu["fill"],
            "ink": menu["ink"],
            "lit": _faded(menu["hover_fill"], menu["hover_opacity"]),
            "row_height": menu["row_height"],
            "padding": menu["padding_x"],
            "radius": menu["radius"],
            "previous": normal_chord(keys.get("previous", ""), platform),
            "next": normal_chord(keys.get("next", ""), platform),
            "confirm": normal_chord(keys.get("confirm", ""), platform),
            "dismiss": normal_chord(keys.get("dismiss", ""), platform),
        }
    return out

def find_count(find, config):
    """The line that says which match is shown, of how many."""
    if not find.get("query"):
        return ""
    if not find.get("total"):
        return say(config, "find_none")
    total = str(find["total"]) + ("+" if find.get("capped") else "")
    name = "find_count_loading" if find.get("loading") else "find_count"
    return say(config, name, current = find["current"], total = total)

def find_bar(state, layer = {}):
    """The row just above the transcript while the find bar is open: its field, the count, and the two step buttons."""
    find = state.get("find", {})
    if not find.get("open") or "focus" not in find:
        return []
    config = client_config(layer)
    inset = config["ui_style"]["column_inset"]
    scale = config["ui_style"].get("text_scale", 1)   # the person's (window_zoom.star)
    return [{
        "kind": "row",
        "key": "find-bar",
        "align": "center",
        "gap": BAR_GAP * scale,
        "padding_top": BAR_PADDING * scale,
        "padding_bottom": BAR_PADDING * scale,
        "padding_left": inset,
        "padding_right": inset,
        "children": [
            {
                "kind": "text_field",
                "key": "find-field",
                "text": find.get("query", ""),
                "focus": find["focus"],
                # What is selected in the transcript is copied first, whatever is selected here.
                "copies": not state.get("transcript", {}).get("selected", False),
                "width_percent": FIELD_WIDTH_PERCENT,
                "flex": "fixed",
            },
            {"kind": "label", "key": "find-count", "text": find_count(find, config), "role": "body_small", "tone": "axis_z"},
            {"kind": "button", "key": "find-previous", "text": say(config, "find_previous"), "variant": "ghost", "size": "sm"},
            {"kind": "button", "key": "find-next", "text": say(config, "find_next"), "variant": "ghost", "size": "sm"},
        ],
    }]

def _bound(keys, chord, platform):
    """What a map of chords binds `chord` to, None for nothing."""
    for name, what in keys.items():
        if normal_chord(name, platform) == chord:
            return what
    return None

def _copy_chords(config, platform):
    copies = [normal_chord(ui_keys(config, platform).get("copy", ""), platform)]
    fixed = MAC_COPY_KEYS
    if pc_keys(platform):
        fixed = ["Command+C" if mac_mode(config) else "Control+C"]
    return copies + [chord for chord in fixed if chord not in copies]

def key_chords(config, platform):
    """Every chord a key of which may be this module's: the engine asks about no other, so that typing calls nothing."""
    names = list(config.get("copy_message_keys", COPY_MESSAGE_KEYS))
    for name, keys in [
        ("find_keys", FIND_KEYS),
        ("find_bar_keys", FIND_BAR_KEYS),
        ("transcript_scroll_keys", TRANSCRIPT_SCROLL_KEYS),
    ]:
        names += config.get(name, keys).keys()
    out = _copy_chords(config, platform)
    for name in names:
        chord = normal_chord(name, platform)
        if chord and chord not in out:
            out.append(chord)
    return out

def _key_actions(state, chord, config):
    """What a key does in the transcript, None for one that is not its. The find bar's keys win while it is open."""
    platform = _platform(state)
    if state.get("transcript", {}).get("selected"):
        if chord in _copy_chords(config, platform):
            return [{"do": "copy_selection"}]
    finding = state.get("find", {}).get("open", False)
    if finding:
        what = _bound(config.get("find_bar_keys", FIND_BAR_KEYS), chord, platform)
        if what != None:
            return [{"do": "find", "what": what}]
    what = _bound(config.get("find_keys", FIND_KEYS), chord, platform)
    if what != None and (finding or what == "open"):
        return [{"do": "find", "what": what}]
    if chord in [normal_chord(name, platform) for name in config.get("copy_message_keys", COPY_MESSAGE_KEYS)]:
        return [{"do": "copy_message"}]
    what = _bound(config.get("transcript_scroll_keys", TRANSCRIPT_SCROLL_KEYS), chord, platform)
    if what != None:
        return [{"do": "scroll_transcript", "what": what}]
    return None

def event(state, event, layer = {}):
    """The actions of what happened in the transcript or its find bar, [] for an event that is not theirs."""
    kind = event["kind"]
    if kind == "text_changed" and event["key"] == "find-field":
        return [{"do": "find", "what": "query", "text": event["text"]}]
    if kind == "pressed" and event["key"] in ["find-previous", "find-next"]:
        return [{"do": "find", "what": event["key"][len("find-"):]}]
    if kind == "find_count":
        return [dict([(k, v) for k, v in event.items() if k != "kind"], do = "find", what = "count")]
    if kind == "transcript_selection":
        return [{"do": "transcript_selected", "selected": event["selected"]}]
    if kind == "copied":
        return [{"do": "sound", "cue": COPIED_CUE}]
    if kind == "image_copied":
        return [{"do": "sound", "cue": IMAGE_COPIED_CUE}]
    if kind == "image_not_copied":
        return [{"do": "image_not_copied", "image": event["image"]}]
    if kind == "image_menu_moved":
        return [{"do": "sound", "cue": MENU_STEP_CUE}]
    if kind in ["quoted", "image_quoted"]:
        return [{"do": "quote", "clip": event["clip"]}]
    if kind != "key" or not event["chord"] or not state.get("session", {}).get("id"):
        return []
    if state.get("menu", {}).get("open") or state.get("modal", {}).get("open") or state.get("link", {}).get("holds"):
        return []   # something stands over the conversation (app/engine/key_order.h)
    config = client_config(layer)
    actions = _key_actions(state, event["chord"], config)
    if actions == None:
        return []
    # A held key's repeats are taken and run nothing, but for the chords a person lists in repeating_keys.
    repeating = [normal_chord(name, _platform(state)) for name in config.get("repeating_keys", [])]
    return _NOTHING if event.get("repeat") and event["chord"] not in repeating else actions

# ---- Tests ----------------------------------------------------------------------------------------------------------

_KEYS = {
    "find_keys": {"Command+F": "open", "Command+G": "next"},
    "find_bar_keys": {"Enter": "next", "Escape": "close"},
    "transcript_scroll_keys": {"PageUp": "page_up", "Control+ArrowDown": "bottom"},
    "copy_message_keys": ["Command+Shift+C"],
}

def _state(open = False, selected = False, platform = "macos", **find):
    return {
        "window": {"platform": platform},
        "session": {"id": "7"},
        "menu": {"open": ""},
        "modal": {"open": ""},
        "find": dict({"open": open, "query": "", "focus": 1, "current": 0, "total": 0, "capped": False}, **find),
        "transcript": {"serial": 3, "session": "7", "what": "page_up", "selected": selected},
    }

def _key(state, chord, repeat = False, layer = _KEYS):
    return event(state, {"kind": "key", "chord": chord, "repeat": repeat}, layer)

def test_keys():
    shut, bar = _state(), _state(open = True)
    for state, chord, want in [
        (shut, "Command+F", [{"do": "find", "what": "open"}]),
        (shut, "Command+G", []),
        (shut, "Enter", []),
        (shut, "Escape", []),
        (bar, "Command+G", [{"do": "find", "what": "next"}]),
        (bar, "Enter", [{"do": "find", "what": "next"}]),
        (bar, "Escape", [{"do": "find", "what": "close"}]),
        (bar, "A", []),
        (shut, "PageUp", [{"do": "scroll_transcript", "what": "page_up"}]),
        (shut, "Control+ArrowDown", [{"do": "scroll_transcript", "what": "bottom"}]),
        (shut, "Command+Shift+C", [{"do": "copy_message"}]),
        (shut, "Command+C", []),
        (_state(selected = True), "Command+C", [{"do": "copy_selection"}]),
        (_state(selected = True), "Control+C", [{"do": "copy_selection"}]),
        (_state(selected = True, platform = "linux"), "Command+C", [{"do": "copy_selection"}]),
        (_state(selected = True, platform = "linux"), "Control+C", []),
    ]:
        got = _key(state, chord)
        if got != want:
            fail(chord + ": " + str(got) + ", not " + str(want))
    rebound = dict(_KEYS, ui_keys = {"copy": "Command+J"})
    for platform in ["macos", "linux"]:
        for chord in ["Command+J", "Command+C"]:
            if _key(_state(selected = True, platform = platform), chord, layer = rebound) != [{"do": "copy_selection"}]:
                fail(chord + " copies on " + platform + " with another key bound to copy")
    if _key(shut, "PageUp", repeat = True) != _NOTHING:
        fail("a held key's repeats run nothing")
    if _key(shut, "PageUp", True, dict(_KEYS, repeating_keys = ["PageUp"]))[0]["do"] != "scroll_transcript":
        fail("but for a chord the person lists")
    if _key(dict(shut, modal = {"open": "secret"}), "PageUp") or _key(dict(shut, session = {}), "PageUp"):
        fail("a card and a tab with no conversation leave the keys")

def test_every_key_is_asked_about():
    for platform in ["macos", "linux"]:
        chords = key_chords(client_config(_KEYS), platform)
        for state in [_state(platform = platform), _state(open = True, selected = True, platform = platform)]:
            for chord in ["Command+F", "Command+G", "Enter", "Escape", "PageUp", "Control+ArrowDown", "Command+Shift+C", "Command+C", "Control+C", "A"]:
                if _key(state, chord) and chord not in chords:
                    fail("the engine never asks about " + chord + " on " + platform)
        if "A" in chords:
            fail("typing asks nothing")

def test_the_count():
    config = client_config({"ui_text": {"find_count": "{current}/{total}", "find_none": "none", "find_count_loading": "{total}..."}})
    for find, want in [
        ({"query": ""}, ""),
        ({"query": "x", "total": 0}, "none"),
        ({"query": "x", "current": 2, "total": 9}, "2/9"),
        ({"query": "x", "current": 2, "total": 100000, "capped": True}, "2/100000+"),
        ({"query": "x", "current": 2, "total": 9, "loading": True}, "9..."),
    ]:
        if find_count(find, config) != want:
            fail("the count of " + str(find) + " is " + find_count(find, config))

def test_the_bar_is_there_while_open():
    if find_bar(_state()) != []:
        fail("closed, there is no bar")
    children = find_bar(_state(open = True, query = "pie"))[0]["children"]
    if [c["key"] for c in children] != ["find-field", "find-count", "find-previous", "find-next"]:
        fail("the field, the count and the two buttons")
    if children[0]["text"] != "pie":
        fail("the field holds the query")
    if not children[0]["copies"] or find_bar(_state(open = True, selected = True))[0]["children"][0]["copies"]:
        fail("what is selected in the transcript is copied before the field's")

def test_events():
    s = _state(open = True)
    for given, want in [
        ({"kind": "text_changed", "key": "find-field", "text": "a"}, {"do": "find", "what": "query", "text": "a"}),
        ({"kind": "pressed", "key": "find-previous"}, {"do": "find", "what": "previous"}),
        ({"kind": "find_count", "session": "7", "current": 1, "total": 2, "capped": False}, {"do": "find", "what": "count", "session": "7", "current": 1, "total": 2, "capped": False}),
        ({"kind": "copied"}, {"do": "sound", "cue": COPIED_CUE}),
        ({"kind": "image_not_copied", "image": "/a.png"}, {"do": "image_not_copied", "image": "/a.png"}),
        ({"kind": "quoted", "clip": "c"}, {"do": "quote", "clip": "c"}),
    ]:
        if event(s, given)[0] != want:
            fail(given["kind"] + ": " + str(event(s, given)))
    if event(s, {"kind": "text_changed", "key": "other", "text": "a"}) or event(s, {"kind": "tab_clicked"}):
        fail("another part's event is not this one's")

def test_the_image_menu_goes_under_a_card_or_a_menu():
    if "image_menu" not in motion(_state()):
        fail("an image has its menu")
    for covering in [{"modal": {"open": "secret"}}, {"menu": {"open": "session"}}]:
        if "image_menu" in motion(dict(_state(), **covering)):
            fail("not under " + str(covering))

def test_motion_follows_the_layer():
    layer = {"ui_colors": {"find_match": "#010203"}, "ui_flags": {"image_copy": False}, "ui_style": {"scroll_page_fraction": 0.5}}
    got = motion(_state(open = True, query = "pie"), layer)
    if got["find"]["match"] != "#010203" or got["page_fraction"] != 0.5 or "image_menu" in got:
        fail("the layer's values reach the transcript")
    if got["request"] != {"serial": 3, "session": "7", "what": "page_up"} or got["find"]["query"] != "pie":
        fail("the request and the query go on")
