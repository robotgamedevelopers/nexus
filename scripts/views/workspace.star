"""Scripting Layer S3: Tab Strip, Group Routing, Command Palette, Key Dispatcher, and Responsive Layout."""

load("scripts/views/ui_dsl.star", "ui")
load("scripts/views/theme.star", "is_hex_color", "resolve_theme")

GROUP_ORDER = ["dashboards", "ais", "terminals", "apps"]
KIND_TO_GROUP = {
    "dashboard": "dashboards",
    "sprint": "dashboards",
    "ai": "ais",
    "terminal": "terminals",
    "app": "apps",
    "extension": "apps",
}

DEFAULT_WINDOW_COMMANDS = [
    ui.command("window.rescue", "Toggle Nexus Overlay", "Command+Backquote", "window", "window.rescue"),
    ui.command("palette.open", "Open Command Palette", "Command+P", "window", "palette.open"),
    ui.command("tab.new_terminal", "New Terminal", "Command+T", "tabs", "open_terminal"),
    ui.command("tab.new_session", "New AI Session", "Command+N", "sessions", "new_session"),
    ui.command("session.load", "Load session", "Command+L", "sessions", "open_session_loader"),
    ui.command("tab.close", "Close Tab or Archive Session", "Command+W", "tabs", "close_tab"),
    ui.command("tab.prev", "Previous Tab", "Command+ArrowLeft", "tabs", "tab_prev"),
    ui.command("tab.next", "Next Tab", "Command+ArrowRight", "tabs", "tab_next"),
    ui.command("zoom.in", "Zoom In", "Command+=", "view", "zoom_in"),
    ui.command("zoom.out", "Zoom Out", "Command+-", "view", "zoom_out"),
]

# These verbs belong to Nexus even when the current engine has no handler.
# Unknown slash-leading input stays a prompt (for example, /tmp or /review).
_SLASH_COMMANDS = {
    "/info": ("info", 0),
    "/usage": ("usage", 0),
    "/model": ("model", 2),
    "/effort": ("effort", 1),
    "/stop": ("stop", 0),
    "/account": ("unavailable", 1),
    "/agents": ("agents", 0),
    "/clear": ("clear", 0),
    "/close": ("close", 1),
    "/compact": ("compact", 0),
    "/goal": ("goal", -1),
    "/help": ("help", 0),
    "/load": ("load", 0),
    "/logout": ("unavailable", 0),
    "/loud": ("loud", 0),
    "/merge": ("merge", 0),
    "/name": ("name", -1),
    "/new": ("new", -1),
    "/quiet": ("quiet", 1),
    "/quit": ("quit", 0),
    "/restart": ("restart", 0),
    "/secrets": ("unavailable", 2),
    "/terminal": ("unavailable", 0),
    "/update": ("unavailable", 0),
    "/login": ("account_hint", -1),
    "/select": ("account_hint", -1),
    "/switch": ("account_hint", -1),
}

# Keep these verbs and the notice in sync with DriverSessionManager::submit_user_command.
_PURCHASE_COMMANDS = ["/upgrade", "/extra-usage", "/buy", "/billing", "/subscribe", "/purchase", "/top-up", "/topup"]
_PURCHASE_NOTICE = "nexus never buys usage, changes a plan or turns extra usage on. Do that in the provider's own settings, outside nexus."

_RESTART_USAGE = "/restart takes nothing after it. It restarts this window only, never the server or any AI's session."

def route_slash_command(text):
    # Permit ordinary surrounding whitespace and normalize argument separators.
    words = text.split()
    if words and words[0].lower() in _PURCHASE_COMMANDS:
        return {"op": "notice", "args": [_PURCHASE_NOTICE]}
    if not words or words[0] not in _SLASH_COMMANDS:
        return {"op": "prompt", "args": []}
    verb = words[0]
    op, max_args = _SLASH_COMMANDS[verb]
    args = words[1:]
    if op == "quiet":
        if args not in [[], ["on"], ["off"]]:
            return {"op": "notice", "args": ["/quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on."]}
        return {"op": "loud" if args == ["off"] else "quiet", "args": []}
    if op == "loud" and args:
        return {"op": "notice", "args": ["/loud takes nothing after it: it turns sounds back on."]}
    if op == "account_hint":
        return {"op": "notice", "args": ["Use /account <email>."]}
    if verb == "/merge" and args:
        return {"op": "notice", "args": ["Use /merge on its own: it merges every session of this AI into one."]}
    if verb == "/close" and args == ["all"]:
        return {"op": "close_all", "args": []}
    if verb == "/close" and args:
        return {"op": "notice", "args": ["/close takes nothing after it but all: /close all closes every session of this AI."]}
    if verb == "/logout" and args:
        return {"op": "notice", "args": ["/logout takes nothing after it: it logs out of this conversation's account."]}
    if op == "goal":
        text = text.strip()[len(verb):].strip()
        return {"op": op, "args": [text] if text else []}
    if op in ["name", "new"]:
        return {"op": op, "args": [" ".join(args)] if args else []}
    if op == "unavailable":
        return {"op": "notice", "args": [verb + " is unavailable in this client"]}
    # The v1 server applies a person's stop to the sessions of this AI.
    if op in ["usage", "agents", "stop", "help"]:
        return {"op": op, "args": []}
    if op == "load" and args:
        return {"op": "notice", "args": ["/load takes nothing after it: it opens this AI's archived sessions, as Command-L does."]}
    if op == "quit" and args:
        return {"op": "notice", "args": ["/quit takes nothing after it: type /quit alone to quit this window."]}
    if op in ["clear", "compact"] and args:
        return {"op": "notice", "args": ["Use " + verb + " on its own."]}
    if op == "restart" and args:
        return {"op": "notice", "args": [_RESTART_USAGE]}
    if len(args) > max_args:
        usage = {"model": "/model [model [effort]]", "effort": "/effort [effort]"}
        return {"op": "notice", "args": ["Use " + usage.get(op, verb)]}
    return {"op": op, "args": args}

def test_route_slash_command():
    cases = [
        ("  /model\tsonnet high\n", "model", ["sonnet", "high"]),
        ("/model", "model", []),
        ("/effort high", "effort", ["high"]),
        ("/usage", "usage", []),
        ("/quiet", "quiet", []),
        (" /quiet   on ", "quiet", []),
        ("/quiet off", "loud", []),
        ("/loud", "loud", []),
        ("/quiet maybe", "notice", ["/quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on."]),
        ("/loud off", "notice", ["/loud takes nothing after it: it turns sounds back on."]),
        ("/quietly", "prompt", []),
        ("  /usage\tignored", "usage", []),
        ("  /Extra-Usage\nmore", "notice", [_PURCHASE_NOTICE]),
        ("/buyout", "prompt", []),
        ("/stop", "stop", []),
        ("  /clear  ", "clear", []),
        ("/clear extra", "notice", ["Use /clear on its own."]),
        ("/goal", "goal", []),
        ("/goal work  on this", "goal", ["work  on this"]),
        ("/compact", "compact", []),
        ("/compact now", "notice", ["Use /compact on its own."]),
        ("/quit", "quit", []),
        ("/restart", "restart", []),
        ("/restart now", "notice", [_RESTART_USAGE]),
        ("/info", "info", []),
        ("/info extra", "notice", ["Use /info"]),
        ("/model a b c", "notice", ["Use /model [model [effort]]"]),
        ("/select example", "notice", ["Use /account <email>."]),
        ("/help", "help", []),
        ("/help anything", "help", []),
        ("/stop all", "stop", []),
        ("/stop now", "stop", []),
        ("/agents", "agents", []),
        ("/new", "new", []),
        ("/new two  words", "new", ["two words"]),
        ("/name clear", "name", ["clear"]),
        ("/merge", "merge", []),
        ("/merge all", "notice", ["Use /merge on its own: it merges every session of this AI into one."]),
        ("/close", "close", []),
        (" /close  all ", "close_all", []),
        ("/close confirm", "notice", ["/close takes nothing after it but all: /close all closes every session of this AI."]),
        ("/logout extra", "notice", ["/logout takes nothing after it: it logs out of this conversation's account."]),
        ("/tmp/example", "prompt", []),
        ("/model_card", "prompt", []),
        ("note /stop", "prompt", []),
        ("", "prompt", []),
    ]
    for text, op, args in cases:
        if route_slash_command(text) != {"op": op, "args": args}:
            fail("unexpected slash command route for " + repr(text))

# Help is window-local. Build from the current command table so unavailable
# commands and retired aliases do not look like working shortcuts.
def help_rows(hold_on_enter = True, mac = False):
    rows = []
    def key(chord):
        if mac:
            return chord.replace("Command+", "Cmd+").replace("Enter", "Return")
        return chord
    def group(title, items):
        if items:
            rows.append(["", title])
            rows.extend(items)
    bindings = {cmd["id"]: [key(cmd["shortcut"]), cmd["title"]] for cmd in DEFAULT_WINDOW_COMMANDS if cmd["shortcut"]}
    def bound(ids):
        return [bindings[name] for name in ids if name in bindings]
    def commands(items):
        return [[verb, label] for verb, label in items if verb in _SLASH_COMMANDS and _SLASH_COMMANDS[verb][0] != "unavailable"]
    group("Essentials", [["Esc", "Back"], ["/help", "Help"]] + bound(["window.rescue", "zoom.in", "zoom.out"]))
    group("Prompt", [
        [key("Enter"), "Hold / send held" if hold_on_enter else "Send"],
        [key("Command+Enter"), "Send now"],
        [key("Shift+Enter"), "New line"],
        ["Up / Down", "Prompt history"],
        [key("Command+F"), "Find"],
        [key("Command+H"), "Hide AI talk"],
    ])
    group("Tabs", bound(["tab.prev", "tab.next", "tab.new_session", "tab.new_terminal", "tab.close"]) +
          commands([("/new", "New session"), ("/terminal", "New terminal")]))
    group("Conversation", bound(["session.load"]) + commands([
        ("/load", "Load session"), ("/clear", "Clear conversation"), ("/compact", "Compact context"),
        ("/merge", "Merge sessions"), ("/goal", "Set goal"), ("/name", "Session name"), ("/stop", "Stop AI"),
    ]))
    group("Model and account", commands([
        ("/account", "Account"), ("/model", "Model"), ("/effort", "Effort"), ("/logout", "Log out"),
        ("/usage", "Usage"), ("/agents", "Active agents"), ("/info", "Session info"), ("/update", "Update harnesses"),
    ]))
    group("Sound", commands([("/quiet", "Mute this AI"), ("/loud", "Unmute this AI")]))
    return rows

def _translate_chord(chord, mac_mode):
    if type(chord) != "string" or not chord:
        return ""
    if not mac_mode:
        return chord
    # Positional PC -> macOS mapping when mac_mode is enabled.
    parts = chord.split("+")
    out = []
    for i in range(len(parts) - 1):
        m = parts[i]
        if m == "Alt":
            out.append("Command")
        elif m == "Super":
            out.append("Option")
        else:
            out.append(m)
    out.append(parts[-1])
    return "+".join(out)

def format_tab_title(tab, tab_labels = {"sprint": "Dashboard"}):
    """Enforce R142: AI tabs display the AI name alone (never session count, state, or badges)."""
    kind = tab.get("kind", "ai")
    if kind == "ai":
        return str(tab.get("name", tab.get("title", "AI")))
    if kind in tab_labels:
        return str(tab_labels[kind])
    return str(tab.get("title", tab.get("name", tab.get("id", ""))))

def order_tabs(tabs_list, tab_labels = {"sprint": "Dashboard"}):
    grouped = {g: [] for g in GROUP_ORDER}
    for t in tabs_list:
        g = KIND_TO_GROUP.get(t.get("kind", "app"), "apps")
        item = {
            "id": str(t["id"]),
            "kind": t.get("kind", "app"),
            "group": g,
            "title": format_tab_title(t, tab_labels),
            "surface_id": t.get("surface_id", ""),
        }
        grouped[g].append(item)
    ordered = []
    for g in GROUP_ORDER:
        for item in grouped[g]:
            ordered.append(item)
    return ordered

def build_command_palette(surfaces = [], filter_query = "", window_cmds = DEFAULT_WINDOW_COMMANDS):
    q = str(filter_query).strip().lower()
    seen = {}
    all_cmds = []
    for c in window_cmds:
        if c["id"] not in seen:
            seen[c["id"]] = True
            all_cmds.append(c)
    for surf in surfaces:
        for c in surf.get("commands", []):
            if c["id"] not in seen:
                seen[c["id"]] = True
                all_cmds.append(c)
    filtered = []
    for c in all_cmds:
        if not q or q in c["id"].lower() or q in c["title"].lower() or q in c.get("category", "").lower():
            filtered.append(c)
    return sorted(filtered, key = lambda c: (c.get("category", "general"), c["title"], c["id"]))

def _open_session_loader(active_tab_kind, primary_ai):
    if active_tab_kind != "ai":
        return {"handled": False, "reason": "session_load_scoped_to_ai"}
    if primary_ai:
        return {"handled": True, "command": "session.load", "intent": "show_notice", "args": {
            "text": "The primary conversation is one session: it has no archived sessions.",
        }}
    return {"handled": True, "command": "session.load", "intent": "open_session_loader", "args": {}}

def dispatch_composer_command(text, active_tab_kind = "ai", primary_ai = False):
    words = text.split()
    if not words or words[0] != "/load" or active_tab_kind != "ai":
        return {"handled": False}
    if len(words) != 1:
        return {"handled": True, "command": "session.load", "intent": "show_notice", "args": {
            "text": "/load takes nothing after it: it opens this AI's archived sessions, as Command-L does.",
        }}
    result = _open_session_loader(active_tab_kind, primary_ai)
    if result["intent"] == "open_session_loader":
        result["clear_draft_on_open"] = True
    return result

def _loader_index(loader, rows):
    return max(0, min(len(rows) - 1, loader.get("index", 0)))

def dispatch_session_loader_key(loader, chord, repeat = False):
    """Route a key while the current tab's loader is visible. Rows arrive in server order."""
    args = {"tab_id": loader["tab_id"]}
    if repeat:
        return {"handled": True, "command": "ui.noop_repeat", "intent": "noop", "args": {}}
    if chord == "Escape":
        return {"handled": True, "command": "session.load.dismiss", "intent": "dismiss_session_loader", "args": args}
    rows = loader.get("rows", [])
    if not rows:
        return {"handled": True, "intent": "noop", "args": {}}
    index = _loader_index(loader, rows)
    if chord == "Enter":
        args["session_id"] = rows[index]["id"]
        return {"handled": True, "command": "session.load.pick", "intent": "restore_session", "args": args}
    if chord in ["ArrowUp", "ArrowDown"]:
        next_index = index + (1 if chord == "ArrowDown" else -1)
        if loader.get("complete", False) and loader.get("wrap", True):
            next_index = next_index % len(rows)
        else:
            next_index = max(0, min(len(rows) - 1, next_index))
        if next_index != index:
            args["index"] = next_index
            return {"handled": True, "command": "session.load.step", "intent": "step_session_loader", "args": args}
    return {"handled": True, "intent": "noop", "args": {}}

def _render_session_loader(loader):
    rows = loader.get("rows", [])
    body = None
    if rows:
        index = _loader_index(loader, rows)
        count = max(1, loader.get("visible_rows", 10))
        first = min(max(0, loader.get("first_visible", 0)), max(0, len(rows) - count))
        first = max(index - count + 1, min(first, index))
        visible = [{"id": str(row["id"]), "label": row["label"]} for row in rows[first:first + count]]
        body = ui.data_table(
            [{"id": "label", "label": ""}],
            visible,
            selected_id = str(rows[index]["id"]),
            on_select = ui.action("session.load.pick", {"tab_id": loader["tab_id"]}),
            key = "ws.session_loader_rows",
        )
    elif loader.get("complete", False) and not loader.get("failed", False):
        body = ui.text(loader.get("empty_text", "No archived sessions"), key = "ws.session_loader_empty")
    return ui.modal(
        loader.get("title", "Load Session"),
        body,
        dismiss_command = "session.load.dismiss",
        key = "ws.session_loader",
    )

_SESSION_WINDOW_KEYS = {
    "Command+ArrowUp": "previous_session",
    "Command+ArrowDown": "next_session",
    "Command+Escape": "stop",
}
_SESSION_MENU_KEYS = {
    "ArrowUp": "previous_session",
    "ArrowDown": "next_session",
    "Enter": "confirm_session",
    "Command+Enter": "confirm_session",
    "Escape": "dismiss_session_menu",
    "Command+Escape": "dismiss_session_menu",
}
_SESSION_MENU_PASSES = [
    "new_session", "close_tab", "archive_session", "select_tab", "tab_prev", "tab_next",
]

def _session_key_result(intent, repeat = False):
    if repeat:
        return {"handled": True, "command": "ui.noop_repeat", "intent": "noop", "args": {}}
    return {"handled": True, "command": "session." + intent, "intent": intent, "args": {}}

# The archive question is keyboard-only. Reject button declarations before
# issuing an archive intent, even if the selected conversation is clean.
def archive_question_spec(label, config = {}):
    dialog = config.get("modals", {}).get("archive_session", {})
    if "buttons" in dialog:
        return {"ok": False, "error": 'a modal has no buttons: Enter answers it and Escape backs out; take "buttons" out'}
    name = label or config.get("ui_text", {}).get("session_unnamed", "new session")
    return {"ok": True, "title": dialog.get("title", "Archive {session}?").replace("{session}", name)}

def dispatch_key(chord, active_tab_kind = "ai", mac_mode = True, repeat = False, custom_bindings = {}, surfaces = [], overlay_open = False, session_menu_open = False, session_menu_repeats = True, session_window_keys = _SESSION_WINDOW_KEYS, session_menu_keys = _SESSION_MENU_KEYS, primary_ai = False, session_loader = None, session_label = "", config = {}):
    norm = _translate_chord(chord, mac_mode)
    loader_open = session_loader != None and active_tab_kind == "ai" and not primary_ai
    session_menu_open = session_menu_open and active_tab_kind == "ai" and not loader_open
    if session_menu_open:
        intent = session_menu_keys.get(norm, session_window_keys.get(norm))
        if norm != "Command+Backquote" and intent != None:
            step = intent in ["previous_session", "next_session"]
            return _session_key_result(intent, repeat and (not step or not session_menu_repeats))

    result = _dispatch_window_key(norm, active_tab_kind, repeat, custom_bindings, surfaces, overlay_open, session_window_keys, primary_ai, session_loader, loader_open)
    if result.get("intent") == "archive_session":
        question = archive_question_spec(session_label, config)
        if not question["ok"]:
            return {"handled": True, "intent": "show_notice", "args": {"text": question["error"]}}
        result["args"] = {"title": question["title"]}
    if not session_menu_open or result.get("intent") == "window.rescue":
        return result
    if result.get("intent") in ["tab_prev", "tab_next"]:
        result["follow_session_menu"] = True
        return result
    if result.get("intent") in _SESSION_MENU_PASSES:
        result["close_session_menu"] = True
        return result
    return _session_key_result("noop")

def _dispatch_window_key(norm, active_tab_kind, repeat, custom_bindings, surfaces, overlay_open, session_window_keys, primary_ai, session_loader, loader_open):
    if not norm:
        return {"handled": False, "reason": "empty_chord"}
    if norm == "Command+Backquote":
        return {"handled": True, "command": "window.rescue", "intent": "window.rescue", "args": {}}
    if overlay_open and not loader_open and norm == "Escape":
        return {"handled": True, "command": "ui.dismiss", "intent": "dismiss_overlay", "args": {}}
    if not loader_open and norm in session_window_keys:
        if active_tab_kind != "ai":
            return {"handled": False, "reason": "session_step_scoped_to_ai"}
        if overlay_open:
            return _session_key_result("noop", True)
        return _session_key_result(session_window_keys[norm], repeat)

    # Tab numbers Command+1..9, 0
    for idx, digit in [(0, "1"), (1, "2"), (2, "3"), (3, "4"), (4, "5"), (5, "6"), (6, "7"), (7, "8"), (8, "9"), (9, "0")]:
        if norm == "Command+" + digit:
            if repeat:
                return _session_key_result("noop", True)
            return {"handled": True, "command": "tab.select", "intent": "select_tab", "args": {"index": idx}}

    if loader_open:
        return dispatch_session_loader_key(session_loader, norm, repeat)

    for cmd in build_command_palette(surfaces, ""):
        if cmd.get("shortcut") == norm:
            handler = cmd.get("handler_intent")
            if handler == "new_session" and active_tab_kind != "ai":
                return {"handled": False, "reason": "new_session_scoped_to_ai"}
            if cmd["id"] == "session.load" and active_tab_kind != "ai":
                return _open_session_loader(active_tab_kind, primary_ai)
            if repeat:
                return {"handled": True, "command": "ui.noop_repeat", "intent": "noop", "args": {}}
            if cmd["id"] == "session.load":
                return _open_session_loader(active_tab_kind, primary_ai)
            if handler == "close_tab" and active_tab_kind == "ai":
                return {"handled": True, "command": cmd["id"], "intent": "archive_session", "args": {}}
            return {"handled": True, "command": cmd["id"], "intent": cmd["handler_intent"], "args": {}}

    if norm in custom_bindings:
        if repeat:
            return {"handled": True, "command": "ui.noop_repeat", "intent": "noop", "args": {}}
        b = custom_bindings[norm]
        return {"handled": True, "command": b, "intent": b, "args": {}}

    return {"handled": False, "reason": "unbound"}

def bridge_session_switch_intent(chord, repeat, session_menu_open, other_overlay_open):
    """Return the session-only action for the native window input bridge."""
    result = dispatch_key(
        chord,
        repeat = repeat,
        overlay_open = other_overlay_open,
        session_menu_open = session_menu_open,
    )
    intent = result.get("intent")
    if intent == "new_session":
        return "noop" if other_overlay_open else intent
    if intent in ["previous_session", "next_session", "confirm_session", "dismiss_session_menu", "stop", "noop"]:
        return intent
    return None

def test_session_switch_keys():
    if dispatch_key("Command+ArrowDown", overlay_open = True)["intent"] != "noop":
        fail("session step cannot open over an existing modal")
    for chord, intent in [
        ("ArrowUp", "previous_session"),
        ("ArrowDown", "next_session"),
        ("Command+ArrowUp", "previous_session"),
        ("Command+ArrowDown", "next_session"),
        ("Enter", "confirm_session"),
        ("Command+Enter", "confirm_session"),
        ("Escape", "dismiss_session_menu"),
        ("Command+Escape", "dismiss_session_menu"),
    ]:
        if dispatch_key(chord, session_menu_open = True)["intent"] != intent:
            fail("open session menu routed " + chord + " incorrectly")
        repeated = dispatch_key(chord, repeat = True, session_menu_open = True)
        expected_repeat = intent if intent in ["previous_session", "next_session"] else "noop"
        if repeated["intent"] != expected_repeat:
            fail("open session menu repeated " + chord + " incorrectly")
    if dispatch_key("ArrowUp", repeat = True, session_menu_open = True, session_menu_repeats = False)["intent"] != "noop":
        fail("session menu repeat preference must be honored")
    if dispatch_key("Command+ArrowUp", repeat = True)["intent"] != "noop":
        fail("a repeat alone cannot open the session menu")
    if dispatch_key("Alt+ArrowDown", "terminal")["handled"]:
        fail("terminal must keep its Alt+Down")
    if dispatch_key("ArrowUp")["handled"] or dispatch_key("Command+Enter")["handled"]:
        fail("closed menu must leave prompt navigation and submit alone")
    for chord, intent in [("Command+N", "new_session"), ("Command+W", "archive_session"), ("Command+2", "select_tab")]:
        passed = dispatch_key(chord, session_menu_open = True)
        if passed["intent"] != intent or not passed.get("close_session_menu"):
            fail("session menu must pass " + chord + " to the workspace")
    for chord in ["Command+ArrowLeft", "Command+ArrowRight"]:
        followed = dispatch_key(chord, session_menu_open = True)
        if not followed.get("follow_session_menu") or followed.get("close_session_menu"):
            fail("tab navigation must preserve the session menu for Escape")
    if dispatch_key("Command+T", session_menu_open = True)["intent"] != "noop":
        fail("unrelated shortcuts must be consumed while the session menu is open")
    if dispatch_key("Command+Backquote", session_menu_open = True)["intent"] != "window.rescue":
        fail("global rescue must remain available")
    rebound = dispatch_key("Command+K", session_window_keys = {"Command+K": "next_session"})
    if rebound["intent"] != "next_session":
        fail("session window bindings must accept fork overrides")
    if bridge_session_switch_intent("Command+N", False, False, False) != "new_session":
        fail("bridge must open a new session")
    if bridge_session_switch_intent("Command+N", False, False, True) != "noop":
        fail("a modal must block session creation")
    if bridge_session_switch_intent("Command+N", True, False, False) != "noop":
        fail("a held new session chord must only run once")
    if bridge_session_switch_intent("Command+Enter", False, True, False) != "confirm_session":
        fail("bridge must expose session confirmation")
    if bridge_session_switch_intent("Command+Escape", False, False, False) != "stop":
        fail("bridge must expose Stop for the active AI")
    if bridge_session_switch_intent("Command+Escape", True, False, False) != "noop":
        fail("a held stop chord must only run once")
    if bridge_session_switch_intent("Command+Escape", False, False, True) != "noop":
        fail("a modal must block Stop")
    if dispatch_key("Alt+Escape", "terminal").get("intent") == "stop":
        fail("Stop is scoped to AI tabs")
    if bridge_session_switch_intent("ArrowDown", False, False, False) != None:
        fail("bridge must leave closed-menu plain arrows alone")

def _session_transcript():
    return ui.transcript_slot(key = "ws.session.transcript")

def _session_body():
    return ui.column([
        _session_transcript(),
        ui.composer(key = "ws.session.composer"),
    ], key = "ws.session.body")

def render_ai_session(_ctx = None):
    return ui.surface("nexus.ai.session", "AI session", root = _session_body())

def _theme_overrides(theme):
    tabs = theme["tab_style"]
    return {
        "tab_style.height": tabs["height"],
        "tab_style.tab_height": tabs["tab_height"],
        "tab_style.selected_opacity": tabs["selected_opacity"],
        "ui_palette.bg0": theme["palette"]["bg0"],
    }

def _session_menu_dot(session, connected, theme):
    # A lost link or an unheard session gets a solid grey menu light.
    activity = session.get("activity")
    look = "grey"
    if connected and activity in ["idle", "busy", "working", "down"]:
        look = ui.resolve_cursor_pip({
            "open_turn": activity in ["busy", "working"],
            "held": activity == "down",
            "credits_out": session.get("credits_out", False),
        })
    tabs = theme["tab_style"]
    ink = tabs["ink"]
    if look == "pulse_blue":
        scanner = theme["transcript_style"].get("scanner_ink")
        ink = scanner if is_hex_color(scanner) else tabs["selected_fill"]
    elif look == "red":
        ink = "#ea3d38"
    dot = ui.cursor_pip(look, size = "sm", key = "ws.session_menu.dot." + str(session["id"]))
    dot["props"]["color"] = ink
    return dot

def _render_session_menu(state, active_id, theme):
    sessions = {s["id"]: s for s in state.get("sessions", {}).get(active_id, [])}
    connected = state.get("link") == "connected"
    rows = []
    for sid in sorted(sessions.keys(), reverse = True):
        session = sessions[sid]
        items = [
            _session_menu_dot(session, connected, theme),
            ui.text(session.get("label", ""), role = "label"),
        ]
        if session.get("shown", False):
            items.append(ui.text("✓", role = "meta"))
        rows.append(ui.row(items, key = "ws.session_menu.row." + str(sid)))
    return ui.modal("Sessions", ui.column(rows), actions = [ui.action("ui.dismiss")], key = "ws.tab_menu_modal")

def test_session_menu_exhaustion():
    theme = resolve_theme()["theme"]
    for activity, connected, expected in [
        ("idle", True, "red"),
        ("busy", True, "pulse_blue"),
        ("working", True, "pulse_blue"),
        ("down", True, "red"),
        ("idle", False, "grey"),
        (None, True, "grey"),
    ]:
        dot = _session_menu_dot({"id": 1, "activity": activity, "credits_out": True}, connected, theme)
        if dot["props"]["look"] != expected:
            fail("unexpected exhausted session dot for " + str(activity))

def render_workspace(state, surfaces = [], palette_open = False, palette_query = "", theme_layer = {}):
    idiom = state.get("idiom", "desktop")
    if idiom not in ["desktop", "tablet", "phone"]:
        idiom = "desktop"
    theme_res = resolve_theme(theme_layer, state.get("theme_mode", "dark"))
    theme = theme_res["theme"] if theme_res["ok"] else resolve_theme()["theme"]
    ordered = order_tabs(state.get("tabs", []), state.get("tab_labels", {"sprint": "Dashboard"}))
    active_id = str(state.get("active_tab", ordered[0]["id"] if ordered else ""))
    active_tab = ordered[0] if ordered else {"id": "", "kind": "dashboard", "title": "Workspace", "surface_id": ""}
    for t in ordered:
        if t["id"] == active_id:
            active_tab = t
            break

    surf_map = {}
    for s in surfaces:
        surf_map[s["id"]] = s
    active_surface = surf_map.get(active_tab.get("surface_id", ""), None)
    if active_surface != None:
        main_pane = active_surface["root"]
    elif active_tab.get("kind") == "ai":
        main_pane = _session_body()
    else:
        main_pane = ui.empty_state("No active surface", "Open a tab or select an AI.")

    tab_menus = state.get("tab_menus", {})
    active_tab_menu = str(tab_menus.get(active_id, "")) if type(tab_menus) == "dict" else ""
    loader = state.get("session_loader")
    if loader != None and (
        active_tab["kind"] != "ai" or
        loader.get("tab_id") != active_tab["id"] or
        state.get("secret_dialog_open", False)
    ):
        loader = None
    overlay_open = bool(
        palette_open or
        loader != None or
        active_tab_menu or
        state.get("menu_open", False) or
        state.get("picker_open", False) or
        state.get("secret_dialog_open", False)
    )
    effective_main = ui.suppress_prompt_for_overlay(main_pane, overlay_open)

    secondary_id = state.get("split_surface_id", "")
    if idiom == "desktop" and secondary_id and secondary_id in surf_map:
        body = ui.split(effective_main, surf_map[secondary_id]["root"], direction = "horizontal", ratio = 0.58, key = "ws.split")
    else:
        body = effective_main

    children = []
    if idiom == "desktop" or idiom == "tablet":
        clock_val = state.get("clock_text", "") if idiom == "desktop" else ""
        strip_items = ui.tabs(ordered, active_id = active_id, group_order = GROUP_ORDER, on_select = ui.action("tab.select"), key = "ws.tabs")
        right_hdr = [ui.text(clock_val, role = "meta", key = "ws.clock")] if clock_val else []
        children.append(ui.toolbar([strip_items], right_hdr, key = "ws.header"))
        children.append(body)
    else:
        # Phone idiom: compact back bar + single body + bottom segmented nav
        children.append(ui.toolbar([ui.button("< Back", ui.action("phone.list"), variant = "ghost", key = "ws.back"), ui.text(active_tab["title"], role = "label")], [], key = "ws.phone_bar"))
        children.append(body)
        nav_opts = [t["title"] for t in ordered]
        children.append(ui.segmented(nav_opts, active_tab["title"], "tab.select", key = "ws.phone_nav"))

    if palette_open:
        matches = build_command_palette(surfaces, palette_query)
        rows = [{"id": c["id"], "title": c["title"], "shortcut": c["shortcut"], "category": c["category"]} for c in matches]
        pal_body = ui.column([
            ui.search_input(palette_query, "Type a command...", "palette.filter", key = "ws.palette_search"),
            ui.data_table(
                [{"id": "title", "label": "Command"}, {"id": "category", "label": "Group"}, {"id": "shortcut", "label": "Key"}],
                rows,
                row_height = 34,
                on_select = ui.action("palette.run"),
                key = "ws.palette_table",
            ),
        ], gap = 8, key = "ws.palette_col")
        children.append(ui.modal("Command Palette", pal_body, actions = [ui.action("palette.close")], open = True, key = "ws.palette_modal"))
    elif loader != None:
        children.append(_render_session_loader(loader))
    elif active_tab_menu == "session_menu" and active_tab["kind"] == "ai":
        children.append(_render_session_menu(state, active_id, theme))
    elif active_tab_menu:
        children.append(ui.modal(active_tab_menu, ui.text("Menu: " + active_tab_menu), actions = [ui.action("ui.dismiss")], open = True, key = "ws.tab_menu_modal"))

    return ui.surface(
        "nexus.workspace",
        "Workspace",
        icon = "layout",
        watches = ["workspace/", "sprint/", "fleet/", "a7/"],
        commands = DEFAULT_WINDOW_COMMANDS,
        theme_overrides = _theme_overrides(theme),
        root = ui.column(children, gap = 0, key = "ws.root"),
    )

def test_workspace_theme_overrides():
    layer = {"ui_colors": {"background": "#101112"}, "tab_style": {"selected_opacity": 0.75}}
    override = render_workspace({"tabs": []}, theme_layer = layer)["theme_overrides"]
    if override["ui_palette.bg0"] != "#101112" or override["tab_style.selected_opacity"] != 0.75:
        fail("workspace lost the named canvas or selected tab opacity")
    layer["ui_palette"] = {"bg0": "#20212280"}
    override = render_workspace({"tabs": []}, theme_layer = layer)["theme_overrides"]
    if override["ui_palette.bg0"] != "#20212280" or override["tab_style.height"] != 52:
        fail("workspace must apply the explicit palette last and keep unspecified tab geometry")

def test_workspace_routing_r142_and_responsive():
    s_sprint = ui.surface("sprint.dashboard", "Dashboard", commands = [ui.command("sprint.land", "Land Ready Card", "Command+Shift+L", "sprint")])
    st = {
        "idiom": "desktop",
        "active_tab": "emma",
        "split_surface_id": "sprint.dashboard",
        "clock_text": "Sun 6 Dec 6:43 PM",
        "tabs": [
            {"id": "term1", "kind": "terminal", "name": "zsh", "surface_id": ""},
            {"id": "emma", "kind": "ai", "name": "Emma", "session_count": 4, "status": "busy", "surface_id": ""},
            {"id": "dash", "kind": "sprint", "name": "sprint", "surface_id": "sprint.dashboard"},
        ],
    }
    ordered = order_tabs(st["tabs"])
    if [t["id"] for t in ordered] != ["dash", "emma", "term1"]:
        fail("tab strip must enforce group order dashboards -> ais -> terminals")
    if ordered[1]["title"] != "Emma":
        fail("R142 violated: AI tab title must remain plain AI name")
    pal = build_command_palette([s_sprint], "land")
    if len(pal) != 1 or pal[0]["id"] != "sprint.land":
        fail("command palette failed to aggregate sprint command")

    # Key routing scoping & repeat discipline
    if dispatch_key("Alt+Backquote", "terminal", True)["command"] != "window.rescue":
        fail("rescue chord must translate Alt->Command and work globally")
    if dispatch_key("Command+ArrowUp", "sprint", True)["handled"]:
        fail("session step must stay scoped to AI tabs")
    if not dispatch_key("Command+ArrowUp", "ai", True)["handled"]:
        fail("session step must handle AI tabs")
    if dispatch_key("Command+N", "ai", True, overlay_open = True)["intent"] != "new_session":
        fail("a session shortcut must work while its menu is open")
    if dispatch_key("Command+N", "ai", True, repeat = True)["intent"] != "noop":
        fail("a held session shortcut must not create another session")
    for kind in ["sprint", "terminal", "app"]:
        if dispatch_key("Command+N", kind, True)["handled"]:
            fail("new session must stay scoped to AI tabs")
    if dispatch_key("Command+T", "ai", True, repeat = True)["intent"] != "noop":
        fail("non-navigation shortcuts must not repeat")
    for chord, intent in [("Command+ArrowLeft", "tab_prev"), ("Command+ArrowRight", "tab_next"), ("Command+1", "select_tab"), ("Command+0", "select_tab")]:
        if dispatch_key(chord)["intent"] != intent:
            fail("tab shortcuts must act on a fresh press")
        if dispatch_key(chord, repeat = True)["intent"] != "noop":
            fail("held tab shortcuts must select only once")

    ws_desk = render_workspace(st, [s_sprint], palette_open = True, palette_query = "land")
    if ws_desk["root"]["children"][1]["type"] != "split":
        fail("desktop workspace with split_surface_id should render split layout")
    st_phone = dict(st)
    st_phone["idiom"] = "phone"
    ws_phone = render_workspace(st_phone, [s_sprint])
    if ws_phone["root"]["children"][-1]["type"] != "segmented":
        fail("phone workspace should render bottom segmented nav")


def test_workspace_r248_overlay_prompt_suppression():
    ai_surf = ui.surface(
        "ai.emma",
        "Emma",
        root = ui.column([
            ui.markdown("Hello Glenn"),
            ui.composer("selected text here", caret = 13, selection_anchor = 0, key = "emma.prompt"),
        ], key = "emma.col"),
    )
    base_state = {
        "idiom": "desktop",
        "active_tab": "emma",
        "tabs": [
            {"id": "emma", "kind": "ai", "name": "Emma", "surface_id": "ai.emma"},
            {"id": "stella", "kind": "ai", "name": "Stella", "surface_id": "ai.emma"},
        ],
    }
    ws_normal = render_workspace(base_state, [ai_surf], palette_open = False)
    comp_normal = ws_normal["root"]["children"][1]["children"][1]["props"]
    if comp_normal["show_caret"] or not comp_normal["show_selection"] or comp_normal["selection_range"] != [0, 13]:
        fail("expected normal workspace AI tab to show the prompt selection: " + str(comp_normal))

    # Command palette, session_menu, account_menu, phone_menu, picker, and secret_dialog all suppress prompt caret & selection!
    ws_pal = render_workspace(base_state, [ai_surf], palette_open = True, palette_query = "")
    comp_pal = ws_pal["root"]["children"][1]["children"][1]["props"]
    if comp_pal["show_caret"] or comp_pal["show_selection"] or comp_pal["focused"]:
        fail("R248 violated under palette_open: " + str(comp_pal))

    for kind in ["session_menu", "account_menu", "phone_menu", "picker", "secret_dialog"]:
        st_menu = dict(base_state)
        st_menu["tab_menus"] = {"emma": kind}
        ws_menu = render_workspace(st_menu, [ai_surf])
        comp_m = ws_menu["root"]["children"][1]["children"][1]["props"]
        if comp_m["show_caret"] or comp_m["show_selection"] or comp_m["focused"]:
            fail("R248 violated under tab menu " + kind + ": " + str(comp_m))
        if comp_m["draft_caret"] != 13 or comp_m["draft_selection_anchor"] != 0:
            fail("R248 lost draft positions under " + kind)

    # Menu open on inactive tab 'stella' must NOT suppress active tab 'emma'!
    st_other = dict(base_state)
    st_other["tab_menus"] = {"stella": "session_menu"}
    ws_other = render_workspace(st_other, [ai_surf])
    comp_other = ws_other["root"]["children"][1]["children"][1]["props"]
    if comp_other["show_caret"] or not comp_other["show_selection"]:
        fail("menu on inactive tab must not suppress active tab prompt")

    if dispatch_key("Escape", "ai", True, overlay_open = True)["intent"] != "dismiss_overlay":
        fail("Escape with overlay_open must return dismiss_overlay")

def test_workspace_load_session_routing():
    command_l = dispatch_key("Command+L", "ai")
    slash_load = dispatch_composer_command(" /load ")
    if command_l["intent"] != "open_session_loader" or slash_load["intent"] != command_l["intent"]:
        fail("Command-L and /load must open the same loader")
    if not slash_load.get("clear_draft_on_open", False):
        fail("/load clears the draft when the loader opens")
    if dispatch_key("Alt+L", "ai") != command_l:
        fail("the existing positional chord translation must apply")
    if dispatch_key("Command+L", "terminal")["handled"]:
        fail("Command-L must stay scoped to AI tabs")
    if dispatch_key("Command+L", "ai", repeat = True)["intent"] != "noop":
        fail("holding Command-L must not open the loader twice")
    if dispatch_key("Command+L", "ai", primary_ai = True) != dispatch_composer_command("/load", primary_ai = True):
        fail("primary conversation must receive the same notice through either entry point")
    invalid = dispatch_composer_command("/load extra words")
    if invalid["intent"] != "show_notice" or invalid.get("clear_draft_on_open", False):
        fail("invalid /load stays in the draft")
    if dispatch_composer_command("/loader")["handled"]:
        fail("unrelated slash commands must pass through")

def test_workspace_load_session_picker():
    loader = {
        "tab_id": "ai-a",
        "rows": [{"id": str(i), "label": "Session " + str(i)} for i in range(30, 14, -1)],
    }
    if dispatch_session_loader_key(loader, "Enter")["args"] != {"tab_id": "ai-a", "session_id": "30"}:
        fail("opening the picker highlights the first server row")
    loader["index"] = 15
    if dispatch_session_loader_key(loader, "ArrowDown")["intent"] != "noop":
        fail("the picker must not wrap before the server sends the last page")
    loader["complete"] = True
    if dispatch_session_loader_key(loader, "ArrowDown")["args"].get("index") != 0:
        fail("the completed picker must wrap at the end")
    if dispatch_session_loader_key(loader, "ArrowDown", repeat = True)["intent"] != "noop":
        fail("selector navigation is press-only")
    if dispatch_session_loader_key(loader, "Escape")["intent"] != "dismiss_session_loader":
        fail("Escape dismisses the loader without a restore")
    for chord in ["Command+L", "Command+W", "Command+ArrowDown", "x"]:
        if dispatch_key(chord, "ai", session_loader = loader)["intent"] != "noop":
            fail("keys outside the selector must not act on the obscured tab: " + chord)
    if dispatch_key("Command+2", "ai", session_loader = loader)["intent"] != "select_tab":
        fail("tab selection must remain available with the picker open")
    state = {
        "active_tab": "ai-a",
        "tabs": [{"id": "ai-a", "kind": "ai", "surface_id": "a"}, {"id": "ai-b", "kind": "ai", "surface_id": "a"}],
        "session_loader": loader,
    }
    ai = ui.surface("a", "AI", root = ui.composer("Draft", key = "ai.prompt"))
    panel = render_workspace(state, [ai])["root"]["children"]
    if panel[1]["props"]["show_caret"]:
        fail("an open loader must suppress prompt focus")
    picker = panel[-1]
    table = picker["children"][0]["props"]
    if picker["props"]["title"] != "Load Session" or len(table["rows"]) != 10:
        fail("the loader renders at most ten rows and uses the stock title")
    if table["rows"][0] != {"id": "24", "label": "Session 24"} or table["selected_id"] != "15":
        fail("render only labels and scroll the viewport to keep the highlight visible")
    if table["on_select"]["args"] != {"tab_id": "ai-a"}:
        fail("pointer selection must identify which tab owns the picker")
    state["active_tab"] = "ai-b"
    if render_workspace(state, [ai])["root"]["children"][-1].get("key") == "ws.session_loader":
        fail("a background tab's loader must never appear over another AI")
    state["active_tab"] = "ai-a"
    state["secret_dialog_open"] = True
    if render_workspace(state, [ai])["root"]["children"][-1].get("key") == "ws.session_loader":
        fail("an incoming secret dialog takes precedence over the loader")
    empty = {"tab_id": "ai-a"}
    if _render_session_loader(empty)["children"]:
        fail("the empty message must wait for the last page")
    empty["complete"] = True
    if _render_session_loader(empty)["children"][0]["props"]["value"] != "No archived sessions":
        fail("a completed empty result must show the empty message")
    empty["failed"] = True
    if _render_session_loader(empty)["children"] or dispatch_session_loader_key(empty, "Enter")["intent"] != "noop":
        fail("a failed empty request must not suggest it succeeded or issue a restore")

def test_ai_session_without_frame_context():
    if render_ai_session()["id"] != "nexus.ai.session":
        fail("the window requests the AI surface without a context argument")
