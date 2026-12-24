#!/usr/bin/env python3
"""The changes record.sh asks v1.0.80's window about: gen_cases.py <checkout of v1.0.80>, one "key<TAB>value" a line, JSON.

Every setting the window has (policy/native/src/ui_layer.rs CLIENT_KEYS; the fields of policy/rules/config.json and those
src/window_app.cpp reads) is given a value it should take and ones it should not: each end of its range and just past it,
and the wrong kind."""
import json
import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1])
config = json.loads((root / "policy/rules/config.json").read_text())
source = (root / "src/window_app.cpp").read_text()
rust = (root / "policy/native/src/ui_layer.rs").read_text()
roots = re.findall(r'"([a-z_]+)"', re.search(r"CLIENT_KEYS: &\[&str\] = &\[(.*?)\];", rust, re.S).group(1))
locked = re.findall(r'\n    \("([a-z_.]+)", "', re.search(r"pub const LOCKED(.*?)\n\];", rust, re.S).group(1))

cases = {}


def case(key, *values):
    for value in values:
        cases[(key, json.dumps(value, ensure_ascii=False, sort_keys=True))] = None


# ---- The fields the validator reads one by one: its own calls say the kind and the range.
SECTIONS = {
    "message_card": re.search(r"bool readMessageCard\(.*?\n\}\n", source, re.S).group(0),
    "transcript_style": re.search(r"bool readTranscriptStyle\(.*?\n\}\n", source, re.S).group(0),
    "tab_style": "\n".join(re.findall(r"read\w+\(doc, style, .*", source)),
    "account_menu": "\n".join(re.findall(r"read\w+\(doc, drop, .*", source)),
    "prompt_style": "\n".join(re.findall(r"read\w+\(doc, box, .*", source)),
}
CONSTANTS = {"kMinRowHeight": 44.0, "style::kBodySize": 28.0}


def number(text):
    text = text.strip()
    return CONSTANTS[text] if text in CONSTANTS else float(text.rstrip("f"))


def tidy(x):
    return int(x) if x == int(x) else round(x, 6)


def points(key, low, high):
    step = 0.01 if high - low <= 10 else 1
    case(key, tidy(low), tidy(high), tidy((low + high) / 2), tidy(low - step), tidy(high + step), str(tidy(low)), True, None)


GOOD_COLOUR = "#12ab9f"
for section, body in SECTIONS.items():
    for kind, field, rest in re.findall(r'read(Points|Color|OptionalColor|Flag|Curve|Motion)\((?:d|doc), \w+, \{"(\w+)", \d+\},?([^)]*)\)', body):
        key = section + "." + field
        if kind == "Points":
            low, high = rest.split(",")[1:3]
            points(key, number(low), number(high))
        elif kind in ("Color", "OptionalColor"):
            case(key, GOOD_COLOUR, "#12AB9F", "#12ab9fff", "#12ab9", "12ab9f", "#12ab9g", "blue", "", 5, None)
        elif kind == "Flag":
            case(key, True, False, 1, "yes", None)
        elif kind == "Motion":
            case(key, "ease", "linear", "wobbly", "", 1, None)
        else:
            case(key, [[0, 1], [1, 0]], [[0, 0], [0.5, 1], [1, 0]], [[0, 1]], [[0.1, 1], [1, 0]], [[0, 1], [0.9, 0]],
                 [[0, 1], [0, 0], [1, 0]], [[0, 2], [1, 0]], [[0, 1, 2], [1, 0]], "ease", 5, [[i / 64, 1] for i in range(65)])

for field, value in config["transcript_style"].items():
    if isinstance(value, dict):
        for name in list(value)[:3]:
            case("transcript_style.{}.{}".format(field, name), GOOD_COLOUR, "Look at {filename}", "", 5)
for field in ["message_inks", "tool_inks", "tool_previews", "tool_prompts"]:
    case("transcript_style." + field, {}, {"Read": GOOD_COLOUR}, {"Read": "blue"}, {"Read": 5}, [], "x", 5)
for field in ["hidden_notice_fragments", "hidden_tool_prefixes"]:
    case("transcript_style." + field, [], ["x"], [""], ["y" * 256], ["y" * 257], ["x"] * 32, ["x"] * 33, [5], "x", {})
case("transcript_style.goal_label", "", "Goal", "g" * 256, "g" * 257, 5)
case("transcript_style.person_headings", "as_prompt", "headings", "bold", "", 5)
case("transcript_style.hide_mode", {}, [], 5, "tool", {"kinds": ["ai"]}, {"other": 1}, {"kinds": []})
case("transcript_style.hide_mode.kinds", [], ["tool"], ["tool", "bus", "notice"], ["ai"], ["person"], "tool", 5, [5])
case("transcript_style.hide_mode.peer_talk", "fold", "show", "hide", "", 5)
case("transcript_style.hide_mode.notice_fragments", [], ["x"], [""], ["y" * 257], ["x"] * 33, "x")
case("transcript_style.compaction", {}, 5, {"other": "x"})
for field in ["fill", "outline", "ink"]:
    case("transcript_style.compaction." + field, GOOD_COLOUR, "oklch(0.5 0.1 30)", "oklch(1 0 0)", "oklch(2 0 0)", "oklch(0.5 0.1)", "blue", 5)
for field in ["running", "done", "merging", "closed_all"]:
    case("transcript_style.compaction." + field, "w", "w" * 64, "w" * 65, "", "a\nb", 5)
case("account_menu.mark", "", "*", "m" * 16, "m" * 17, 5)

# ---- The ui_ sections, whose fields are config.json's own.
# src/window_app.cpp, after the generated reads: the fields with a range of their own.
BOUNDED = set(re.findall(r"(?:metricsValue|surface\.ui)\.(\w+)", source))
for field in config["ui_style"]:
    key = "ui_style." + field
    case(key, 0, 1, 4096, 4097, -1, "1", None)
    if field in BOUNDED:
        case(key, 0.004, 0.01, 0.05, 0.1, 0.4, 0.5, 0.99, 1.01, 2, 3, 3.5, 8, 8.5, 16, 17, 64, 65, 99, 100, 101, 200, 201)
for field in config["ui_scroll"]:
    case("ui_scroll." + field, 1, 0)
for field in config["ui_colors"]:
    case("ui_colors." + field, GOOD_COLOUR, "#12ab9fff", "blue", "", 5, None)
for field in config["ui_text"]:
    case("ui_text." + field, "Other words", "", 5)
case("ui_text.image_copy", "w" * 4096, "w" * 4097, None, ["x"], "{image}")
for field in config["ui_keys"]:
    case("ui_keys." + field, "Command+J", "F5", "", "Hyper+J", "Command+", "J", 5)
for field in config["ui_flags"]:
    case("ui_flags." + field, True, False, 1, "yes", None)
case("ui_flags.hide_on_blur", True, 5)
for field in config["ui_fonts"]:
    case("ui_fonts." + field, "Serif", "", "f" * 4096, "f" * 4097, 5)
SLOTS = re.findall(r'"(\w+)"', re.search(r"slots = \{(.*?)\};", source).group(1))
for slot in SLOTS + ["creditsFill", "creditsOutline", "switchFill", "cursorIdle"]:
    case("ui_palette." + slot, GOOD_COLOUR, "#12ab9fcc", "#12ab9", "blue", 5)
case("ui_palette.bg0", "#ffffff")
case("ui_palette.text1", "#111418")
case("ui_colors.background", "#ffffff")

# ---- Lists, maps, words and the clock.
case("notification_quiet_ais", [], ["ada"], [""], ["a" * 64], ["a" * 65], ["a"] * 256, ["a"] * 257, [5], "ada", {})
case("hide_when_apps_open", [], ["com.example.launcher"], [""], ["a" * 255], ["a" * 256], ["a"] * 64, ["a"] * 65, [5], "x", {})
for field, count in [("weekdays", 7), ("months", 12)]:
    case("clock." + field, ["n"] * count, ["n"] * (count - 1), ["n"] * (count + 1), ["n" * 64] * count, ["n" * 65] * count, [5] * count, "x", 5)
for field in ["am", "pm"]:
    case("clock." + field, "", "x" * 64, "x" * 65, 5)
case("clock.visible", True, False, 0, 1, "", "no")
case("clock.format", "", "{hour24}:{minute}:{second}", "f" * 256, "f" * 257, "{zone}", "{", 5)
case("clock.zone", "UTC")
SOUND = {"from_hz": (40, 8000), "to_hz": (40, 8000), "duration_ms": (5, 1500), "notes": (1, 4), "gain": (0, 1), "attack_ms": (0, 100),
         "decay_ms": (0, 4000), "sweep_ms": (0, 1000), "gap_ms": (0, 1000)}
for field, (low, high) in SOUND.items():
    points("sounds.send." + field, low, high)
case("sounds.send.notes", 2.5)
case("sounds.send.synth", True, 1)
case("sounds.send.noise", True, "x")
case("sounds.send.volume", 1)
case("sounds.no_such_cue", {"gain": 0.1}, 5, "ding")
for cue in config["sounds"]:
    case("sounds." + cue, "send", "ding", 5, {"gain": 0.2})
case("sounds.menu_open", {"parts": ["chick", "step"]}, {"parts": ["chick"]}, {"parts": ["chick", "session_close"]},
     {"parts": ["chick", {"from_hz": 500}]}, {"parts": ["chick", "step"], "gain": 1}, {"parts": ["step"] * 4}, {"parts": ["step"] * 5})
case("account_auto_label", "auto", "a" * 64, "a" * 65, "", "a\nb", 5)
case("tab_labels.sprint", "Board", "", 5, "t" * 512, "t" * 513)
case("tab_labels.ai", "Board")
case("overlay_opacity", 0, 0.5, 1, -0.01, 1.01, "1", None)
case("lock_idle_minutes", 1, 10, 240, 241, 0, 1.5, None, "10")
case("quote_style.show_marks", True, False, 5)
case("quote_style.outline_width", 0, 3, 100, -1, "3")
case("terminal_undo_close_seconds", 0, 0.5, 86400, 86401, -1, "5")
case("terminal_undo_close_kept", 0, 1, 1024, 1025, 0.5, -1, "5")
for flag in ["centered_account_menu", "sign_in_on_select", "show_tabs", "tab_navigation_wrap"]:
    case(flag, True, False, 1, "yes")
case("close_session.confirm", "/close yes", "", 5)
case("command_help", {}, {"/help": "Words"}, {"/help": 5}, {"/nothing": "x"})
case("command_help./help", "Words", 5)
case("prompt_commands", [], ["/account"], ["/nothing"], [5], "/account", {})

# ---- The key maps: a chord and what it does.
MAPS = {
    "window_keys": ["new_session", "next_session", "stop", "none", ""], "account_picker_keys": ["open", "next", "confirm"],
    "account_picker_shortcuts": ["open", "next", "confirm"], "account_shortcuts": ["account", "login", "logout"],
    "account_switch_keys": ["ada", "switch"], "copy_message_keys": [], "find_keys": ["open", "next", "previous", "close"],
    "find_bar_keys": ["next", "close", "open"], "limit_choice_keys": ["account", "model"], "output_selection_keys": ["previous", "quote"],
    "prompt_selection_shortcuts": ["start", "end"], "tab_navigation": [1, -1, 2, 0, 2000, 1.5], "transcript_scroll_keys": ["top", "page_down"],
    "clear_draft_keys": [], "reload_dashboard_keys": [], "repeating_keys": [], "session_menu_passes": [],
}
for name, actions in MAPS.items():
    if actions:
        case(name, {}, {"Hyper+J": actions[0]}, {"Command+J": 5}, {"Command+J": "nonsense"}, {"": actions[0]}, [])
        for action in actions:
            case(name, {"Command+J": action})
        case(name, {"Command+J": actions[0], "Command+1": actions[0]}, {"Command+N": actions[0]}, {"Command+Shift+C": actions[0]})
        case(name + ".Command+J", actions[0])
    else:
        case(name, [], ["Command+J"], ["Hyper+J"], [""], [5], ["Command+1"], ["Command+N"], ["Command+J", "Command+J"], "Command+J", {})
case("session_menu_passes", ["new_session"], ["select_tab", "help"], ["fly"], ["step_session"], ["help"] * 32, ["help"] * 33)
case("repeating_keys", ["Command+ArrowLeft"], ["Command+J"] * 129)

# ---- Tab types, modals, the help sheet and the phone.
TYPE = {"id": "notes", "title": "Notes", "group": "notes"}
case("tab_types", [], [TYPE], [dict(TYPE, closable=True)], [dict(TYPE, closable=1)], [dict(TYPE, id="a b")], [dict(TYPE, id="ai")], [dict(TYPE, title="")],
     [TYPE, TYPE], [{"id": "notes"}], [5], {}, [dict(TYPE, native="n", service="s")], [dict(TYPE, group="g" * 65)], [dict(TYPE, group="ais")])
MODAL = {"title": "Sure?", "action": "logout"}
case("modals", {}, {"mine": MODAL}, {"mine": {}}, {"mine": 5}, [], {"mine": dict(MODAL, action="fly")}, {"mine": dict(MODAL, title="")},
     {"mine": dict(MODAL, title="t" * 257)}, {"mine": dict(MODAL, lines=["a", "b"])}, {"mine": dict(MODAL, lines=["a"] * 5)}, {"mine": dict(MODAL, lines=[""])},
     {"mine": dict(MODAL, lines="a")}, {"mine": dict(MODAL, buttons=[])}, {"mine": dict(MODAL, fields=[{"kind": "secret"}])},
     {"mine": dict(MODAL, action="vault", fields=[{"kind": "secret"}])}, {"mine": dict(MODAL, action="vault", fields=[{"kind": "text"}])},
     {"mine": dict(MODAL, action="vault", fields=[{"kind": "secret"}, {"kind": "held"}])}, {"mine": dict(MODAL, action="vault", fields=[{"kind": "secret", "placeholder": ""}])},
     {"mine": dict(MODAL, own_cue=1)}, {"mine": dict(MODAL, cancel_cue="no")}, {"mine": dict(MODAL, open_cue=0)}, {"mine": dict(MODAL, accept_cue="send")},
     {"mine": dict(MODAL, accept_cue="select")}, {"mine": dict(MODAL, title_align="right")}, {"mine": dict(MODAL, title_align="left")},
     {"mine": dict(MODAL, title_size="small")}, {"mine": dict(MODAL, title_size="body")}, {"m" * 65: MODAL}, {"m" + str(i): MODAL for i in range(40)})
for modal in ["archive_session", "logout", "server", "secret", "vault"]:
    case("modals." + modal + ".title", "Other words", "", 5)
case("help", {}, 5, [], {"size": 1})
for field in ["size", "gap", "columns", "key_ink", "groups", "fill", "text_size"]:
    case("help." + field, 1, GOOD_COLOUR, "x", [], {})
case("phone", {}, 5, [], {"order": ["ai"]}, {"other": 1})
for field in ["order", "tabs", "menu", "talk", "names"]:
    case("phone." + field, [], {}, ["ai"], 5)

# ---- Every root: the wrong kind; every section: a field that is none.
for name in roots:
    case(name, 5, "x", [], {}, True, None)
for name in list(SECTIONS) + ["ui_style", "ui_colors", "ui_text", "ui_flags", "ui_fonts", "ui_palette", "quote_style", "clock", "close_session"]:
    case(name + ".no_such_field", 1)
for key in locked:
    case(key, "x")

for key, value in cases:
    print(json.dumps(key) + "\t" + value)
