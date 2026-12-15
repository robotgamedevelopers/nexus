"""Game Layer S3: Tab Strip, Group Routing, Command Palette, Key Dispatcher, and Responsive Layout."""

load("game/views/ui_dsl.star", "ui")
load("game/views/theme.star", "resolve_theme")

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
    "/agents": ("unavailable", 0),
    "/clear": ("unavailable", 0),
    "/close": ("unavailable", 1),
    "/compact": ("unavailable", 0),
    "/goal": ("unavailable", -1),
    "/help": ("unavailable", 0),
    "/load": ("unavailable", 0),
    "/logout": ("unavailable", 0),
    "/loud": ("unavailable", 0),
    "/merge": ("unavailable", 0),
    "/name": ("unavailable", -1),
    "/new": ("unavailable", -1),
    "/quiet": ("unavailable", 0),
    "/quit": ("unavailable", 0),
    "/restart": ("unavailable", 0),
    "/secrets": ("unavailable", 2),
    "/terminal": ("unavailable", 0),
    "/update": ("unavailable", 0),
    "/login": ("account_hint", -1),
    "/select": ("account_hint", -1),
    "/switch": ("account_hint", -1),
}

def route_slash_command(text):
    # Permit ordinary surrounding whitespace and normalize argument separators.
    words = text.split()
    if not words or words[0] not in _SLASH_COMMANDS:
        return {"op": "prompt", "args": []}
    verb = words[0]
    op, max_args = _SLASH_COMMANDS[verb]
    args = words[1:]
    if op == "account_hint":
        return {"op": "notice", "args": ["Use /account"]}
    if op == "unavailable":
        return {"op": "notice", "args": [verb + " is unavailable in this client"]}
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
        ("/stop", "stop", []),
        ("/info", "info", []),
        ("/info extra", "notice", ["Use /info"]),
        ("/model a b c", "notice", ["Use /model [model [effort]]"]),
        ("/select example", "notice", ["Use /account"]),
        ("/help", "notice", ["/help is unavailable in this client"]),
        ("/tmp/example", "prompt", []),
        ("/model_card", "prompt", []),
        ("note /stop", "prompt", []),
        ("", "prompt", []),
    ]
    for text, op, args in cases:
        if route_slash_command(text) != {"op": op, "args": args}:
            fail("unexpected slash command route for " + repr(text))

_REPEATABLE_INTENTS = {"tab_prev": True, "tab_next": True}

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

def dispatch_key(chord, active_tab_kind = "ai", mac_mode = True, repeat = False, custom_bindings = {}, surfaces = [], overlay_open = False):
    norm = _translate_chord(chord, mac_mode)
    if not norm:
        return {"handled": False, "reason": "empty_chord"}
    if norm == "Command+Backquote":
        return {"handled": True, "command": "window.rescue", "intent": "window.rescue", "args": {}}
    if overlay_open and norm == "Escape":
        return {"handled": True, "command": "ui.dismiss", "intent": "dismiss_overlay", "args": {}}
    # R165/R166: only tab_1..tab_10 and tab_prev/tab_next repeat while held.
    if norm in ["Command+ArrowUp", "Command+ArrowDown"]:
        if active_tab_kind != "ai":
            return {"handled": False, "reason": "session_step_scoped_to_ai"}
        if repeat:
            return {"handled": True, "command": "ui.noop_repeat", "intent": "noop", "args": {}}
        intent = "previous_session" if norm == "Command+ArrowUp" else "next_session"
        return {"handled": True, "command": "session." + intent, "intent": intent, "args": {}}

    # Tab numbers Command+1..9, 0
    for idx, digit in [(0, "1"), (1, "2"), (2, "3"), (3, "4"), (4, "5"), (5, "6"), (6, "7"), (7, "8"), (8, "9"), (9, "0")]:
        if norm == "Command+" + digit:
            return {"handled": True, "command": "tab.select", "intent": "select_tab", "args": {"index": idx}}

    for cmd in build_command_palette(surfaces, ""):
        if cmd.get("shortcut") == norm:
            is_rep = cmd.get("handler_intent") in _REPEATABLE_INTENTS
            if repeat and not is_rep:
                return {"handled": True, "command": "ui.noop_repeat", "intent": "noop", "args": {}}
            return {"handled": True, "command": cmd["id"], "intent": cmd["handler_intent"], "args": {}}

    if norm in custom_bindings:
        if repeat:
            return {"handled": True, "command": "ui.noop_repeat", "intent": "noop", "args": {}}
        b = custom_bindings[norm]
        return {"handled": True, "command": b, "intent": b, "args": {}}

    return {"handled": False, "reason": "unbound"}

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
    main_pane = active_surface["root"] if active_surface != None else ui.empty_state("No active surface", "Open a tab or select an AI.")

    tab_menus = state.get("tab_menus", {})
    active_tab_menu = str(tab_menus.get(active_id, "")) if type(tab_menus) == "dict" else ""
    overlay_open = bool(
        palette_open or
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
    elif active_tab_menu:
        children.append(ui.modal(active_tab_menu, ui.text("Menu: " + active_tab_menu), actions = [ui.action("ui.dismiss")], open = True, key = "ws.tab_menu_modal"))

    return ui.surface(
        "nexus.workspace",
        "Workspace",
        icon = "layout",
        watches = ["workspace/", "sprint/", "fleet/", "a7/"],
        commands = DEFAULT_WINDOW_COMMANDS,
        theme_overrides = {"tab_style.height": theme["tab_style"]["height"], "tab_style.tab_height": theme["tab_style"]["tab_height"]},
        root = ui.column(children, gap = 0, key = "ws.root"),
    )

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
    if dispatch_key("Command+T", "ai", True, repeat = True)["intent"] != "noop":
        fail("non-navigation shortcuts must not repeat")
    if dispatch_key("Command+ArrowRight", "ai", True, repeat = True)["intent"] != "tab_next":
        fail("tab_navigation must repeat cleanly")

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
