"""Everything the engine asks the game for, for the tests of the window's settings (window_settings_test.cpp,
app/window_prax/tests/settings_test.cpp): in the states where the parts of the window show, ask(name, layer) is one answer.
app/engine: window_host.cpp, window_key_rules.cpp, prompt_keys.cpp, window_sounds.cpp, window_overlay.cpp."""

load("scripts/views/window.star", "event", "frame")
load("scripts/views/session_labels.star", "opening_prompt")
load("scripts/views/window_config.star", "WINDOW_KEYS", "client_config")
load("scripts/views/window_prompt.star", "prompt_actions", "prompt_chords")
load("scripts/views/window_overlay.star", overlay_settings = "settings")
load("scripts/views/window_rules.star", "key_chords", "session_key")
load("scripts/views/window_sounds.star", sound_event = "event", cue = "cue")

# Only what the engine sends (app/engine/window_sections): a field made up here would count a setting as read that is not.
_TABS = [
    {"id": "1", "kind": "dashboard", "ai": "", "title": "sprint"},
    {"id": "2", "kind": "ai", "ai": "ada", "title": "ada", "account": {"label": "work"}},
    {"id": "3", "kind": "ai", "ai": "bo", "title": "bo"},
    {"id": "4", "kind": "terminal", "ai": "", "title": "shell"},
]
_SESSIONS = [
    {"id": "44", "name": "", "look": "pulse", "shown": False}, {"id": "31", "name": "the build", "look": "red", "shown": True},
    {"id": "30", "name": "notes", "look": "outline", "shown": False}, {"id": "29", "name": "old", "look": "grey", "shown": False},
]
_RESETS = {"weekday": 1, "day": 2, "month": 3, "year": 2026, "hour": 15, "minute": 4}

def _state(selected = "2", platform = "linux", **over):
    out = {
        "window": {"width": 1000, "height": 780, "platform": platform, "version": "2.0.0"},
        "clock": {"weekday": 2, "day": 3, "month": 4, "year": 2026, "hour": 9, "minute": 5, "second": 7},
        "lock": {"locked": False}, "link": {"ready": True},
        "tabs": {"tabs": _TABS, "selected": selected},
        "session": {"id": "31", "ai": "ada", "hide": True, "problem": "Not sent.", "sign_in": "No.", "cut": {"omitted": 40000, "given": 32768}, "said": "Said.",
                   
                    "credits": {"account": "ada@example.com", "resets": _RESETS}},
        "cursor": {"session": "31", "look": "pulse", "agents": 3, "nudges": 1, "others": [{"session": "44", "look": "red", "agents": 0}]},
        "prompt": {"empty": False, "held": "Held.", "focused": True, "top": 700},
        "menu": {"open": "", "sessions": _SESSIONS}, "modal": {"open": ""}, "secrets": {"ask": None},
        "find": {"open": False}, "transcript": {"serial": 1, "session": "31", "what": "", "selected": True}, "terminal": {},
    }
    if selected in ["1", "4"]:
        out["session"] = {}
    out.update(over)
    return out

# The pickers (app/engine/window_sections/picker.cpp).
_CATALOG = {"order": ["fast", "deep"], "models": {"fast": ["low", "high"], "deep": ["low", "medium", "high"]}, "contexts": {},
            "resolved": {"fast": "fast-4"}, "default_efforts": {"deep": "medium"}}
_ACCOUNTS = [{"name": "work", "label": "Work", "email": "", "needs_sign_in": False}, {"name": "home", "label": "", "email": "ada@example.com", "needs_sign_in": True}]

def _picker(kind, value = "", **more):
    return _state(picker = dict({"kind": kind, "value": value}, **more))

_PICKERS = {
    "the models": _picker("model", model = "fast", effort = "", catalog = _CATALOG),
    "the efforts": _picker("effort", model = "deep", effort = "", catalog = _CATALOG),
    "the archived sessions": _picker("load", archived = [{"id": str(n), "label": "session " + str(n)} for n in range(40, 0, -1)], archived_end = True),
    "no archived session": _picker("load", archived = [], archived_end = True),
    "the accounts": _picker("account", account = "work", accounts = _ACCOUNTS),
    "no account": _picker("account", account = "", accounts = []),
    "accounts not told of": _picker("account", account = "", accounts = None),
}

def _find(total, **more):
    return dict({"open": True, "query": "a", "focus": 1, "current": 1, "total": total, "capped": False, "loading": False}, **more)

def _ask(kind):
    return {"ask": {"kind": kind, "id": "4", "account": "work", "what": "KEY", "asker": "ada", "why": "", "own": "", "provider": ""}}

def _locked(platform, reason, **more):
    return _state(platform = platform, lock = dict({"locked": True, "prompting": False, "reason": reason, "detail": "why"}, **more))

_FRAMES = {
    "conversation": _state(find = _find(0)),
    "conversation, a Mac": _state(platform = "macos", find = _find(3)),
    "another": _state(selected = "3", find = _find(3, loading = True)),
    "under a camera": dict(_state(platform = "macos"), window = {"width": 1000, "height": 780, "platform": "macos", "version": "2",
                                                                 "notch": {"left": 400, "top": 0, "right": 600, "bottom": 40}}),
    "under a camera, narrow": dict(_state(platform = "macos"), window = {"width": 640, "height": 780, "platform": "macos", "version": "2",
                                                                         "notch": {"left": 290, "top": 0, "right": 350, "bottom": 40}}),
    # The one state with an address, which app_window_prax_settings_test never draws: a page is fetched.
    "a dashboard": _state(selected = "1", tabs = {"selected": "1", "tabs": [
        dict(_TABS[0], url = "https://sprint.example/", profile = "sprint"),
    ] + _TABS[1:]}),
    "a terminal": _state(selected = "4"),
    "disconnected": _state(link = {"ready": True, "holds": True, "refusal": ""}),
    "no link": _state(link = {"ready": False}, tabs = {"tabs": [], "selected": ""}, session = {}),
    "help": _state(modal = {"open": "help"}),
    "help, a Mac": _state(platform = "macos", modal = {"open": "help"}),
    "archive": _state(modal = {"open": "archive", "session": ""}),
    "a secret": _state(modal = {"open": "secret"}, secrets = _ask("secret")),
    "a code": _state(modal = {"open": "secret"}, secrets = _ask("code")),
    "locked, asking": _locked("macos", "", prompting = True),
}
def _more_frames():
    out = {}
    for platform, reasons in [("macos", ["", "sleep", "screen", "switch", "background", "idle"]), ("linux", ["failed", "cancelled"]), ("windows", ["unavailable"])]:
        for reason in reasons:
            out["locked, " + platform + ", " + reason] = _locked(platform, reason)
    return out

_ALL_FRAMES = dict(dict(_FRAMES, **_PICKERS), **_more_frames())

_PRESSES = [
    dict({"held": False, "busy": False, "queued": 0, "waits": True}, **p) for p in [
        {"key": "Enter", "text": "/close confirm"}, {"key": "Enter", "text": "/close yes"}, {"key": "Enter", "text": "/account"},
        {"key": "Enter", "text": "/account", "ai": "ada", "accounts": _ACCOUNTS}, {"key": "Enter", "text": "/account a b", "accounts": _ACCOUNTS},
        {"key": "Enter", "text": "/model"}, {"key": "Enter", "text": "/nothing"}, {"key": "Enter", "text": "/help"}, {"key": "Enter", "text": "hi", "held": True, "too_long": True},
        {"key": "Enter", "text": "/quit"}, {"key": "Enter", "text": "/secrets a b c"}, {"key": "Enter", "text": "/load"},
        {"key": "Enter", "text": "hi"}, {"key": "clear", "text": "hi"},
    ]
]
_CUES = ["startup", "open", "close", "nudge", "hold", "send", "discard", "tab", "session_close", "session_new", "ready", "copy", "modal_open",
         "select", "confirm", "cancel", "dialog", "step", "session_menu_open", "menu_close", "menu_open"]

def beside(layer, other):
    out = dict(other)
    for name, value in layer.items():
        out[name] = dict(out[name], **value) if type(out.get(name)) == "dict" and type(value) == "dict" else value
    return out

# Whether a layer says anything the shipped settings do not.
def says(layer):
    return client_config(layer) != client_config({})

def names():
    return ["frame:" + name for name in _ALL_FRAMES] + ["small"]

# What a setting of keys is judged by: a press and what an element is given. A row of /help that names a chord, or a chord
# the engine asks about, is nothing done.
def names_of_keys():
    return [name for name in names() if not name.startswith("frame:help")]

def action_names():
    return sorted({action: True for action in WINDOW_KEYS.values()}.keys())

# Whether a press of a chord bound to a window_keys action does something, on some tab, with nothing open.
def action_acts(action):
    layer = {"window_keys": {"Command+J": action}}
    press = {"kind": "key", "chord": "Command+J", "repeat": False}
    tabs = _TABS + [{"id": str(n), "kind": "terminal", "ai": "", "title": "shell"} for n in range(5, 13)]
    for selected in ["1", "2", "3", "4"]:
        state = _state(selected = selected, tabs = {"tabs": tabs, "selected": selected})
        if [a for a in event(state, press, layer) if a["do"] != "none"]:
            return True
    taken = session_key("Command+J", False, False, False, layer, "linux")
    return taken != None and taken.get("do") not in [None, "none"]

def key_names(layer):
    chords = key_chords({}, "linux")
    mine = key_chords(layer, "linux")
    every = sorted({c: True for c in chords["window"] + mine["window"] + chords["session"] + mine["session"]}.keys())
    return ["event:" + c for c in every]

def ask(name, layer):
    kind, _, what = name.partition(":")
    if kind == "frame":
        return frame(_ALL_FRAMES[what], layer)
    if kind == "event":
        press = {"kind": "key", "chord": what, "repeat": False}
        return [
            event(_state(), press, layer), event(_state(), dict(press, repeat = True), layer), event(_state(find = _find(3)), press, layer),
            session_key(what, False, False, False, layer, "linux"), session_key(what, False, True, False, layer, "linux"),
            event(_locked("linux", ""), press, layer), event(_state(modal = {"open": "archive", "session": ""}), press, layer),
            event(_state(selected = "4"), press, layer), event(_state(selected = "1"), press, layer),
        ] + [event(_PICKERS[p], press, layer) for p in ["the models", "the archived sessions", "the accounts"]]
    return [
        prompt_chords(layer, "linux"), prompt_chords(layer, "macos"), [prompt_actions(p, layer) for p in _PRESSES],
        [cue(c, layer) for c in _CUES], overlay_settings(layer), opening_prompt(layer),
        event(_PICKERS["the models"], {"kind": "key", "chord": "ArrowUp", "repeat": False}, layer),   # up from the first row
    ]
