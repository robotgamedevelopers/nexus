"""Game Layer S3: Canonical Declarative Widget Vocabulary aligned 1-for-1 with Engine A11/A13."""

LAYOUT_TYPES = [
    "column", "row", "stack", "split", "grid", "scroll",
    "card", "section", "collapsible", "tabs", "modal", "toolbar",
]
CONTENT_TYPES = [
    "text", "badge", "markdown", "code_diff", "kv_list", "data_table", "empty_state",
]
TELEMETRY_TYPES = [
    "cursor_pip", "knight_rider", "meter", "sparkline", "log_stream", "terminal_slot", "composer",
]
CONTROL_TYPES = [
    "button", "toggle", "segmented", "select", "text_input", "search_input",
]
ALL_WIDGET_TYPES = LAYOUT_TYPES + CONTENT_TYPES + TELEMETRY_TYPES + CONTROL_TYPES

WAIT_SIGNAL_FIELDS = [
    "open_turn",
    "driver_starting",
    "recovery_owed",
    "harness_busy",
    "queued_prompts",
    "queued_continuations",
    "queued_wakeable_bus",
    "pending_self_wake",
    "wake_retry_pending",
    "pending_nexus_own",
    "pending_ssh_job",
]

def _node(wtype, props = {}, children = [], key = None):
    if wtype not in ALL_WIDGET_TYPES:
        fail("ui_dsl: unknown widget type " + str(wtype))
    n = {"type": wtype, "props": dict(props), "children": list(children)}
    if key != None and str(key) != "":
        n["key"] = str(key)
    return n

def action(command_id, args = {}, confirm = None):
    if type(command_id) != "string" or not command_id:
        fail("ui.action requires non-empty command_id")
    if type(args) != "dict":
        fail("ui.action args must be a dict")
    act = {"kind": "action", "command": command_id, "args": dict(args)}
    if confirm != None:
        act["confirm"] = confirm
    return act

def command(id, title, shortcut = "", category = "general", handler_intent = None):
    if type(id) != "string" or not id or type(title) != "string" or not title:
        fail("ui.command requires non-empty id and title")
    return {
        "kind": "command",
        "id": id,
        "title": title,
        "shortcut": str(shortcut),
        "category": str(category),
        "handler_intent": str(handler_intent) if handler_intent else id,
    }

def resolve_cursor_pip(state_or_inputs):
    """Enforce R239 cursor precedence: never grey while any wait/turn/wake/own/ssh/goal is pending."""
    if type(state_or_inputs) == "string":
        s = state_or_inputs
        if s in ["pulse_blue", "grey", "red", "outline", "none"]:
            return s
        return "grey"
    inp = state_or_inputs if type(state_or_inputs) == "dict" else {}
    if inp.get("credits_out", False):
        return "none"
    if inp.get("link_lost", False):
        return "outline"
    has_wait = bool(inp.get("child_agents", 0) > 0) or bool(str(inp.get("goal", "")).strip())
    for k in WAIT_SIGNAL_FIELDS:
        if inp.get(k, False):
            has_wait = True
            break
    if has_wait:
        return "pulse_blue"
    if inp.get("held", False) or inp.get("broken_config", False) or inp.get("crashed", False) or inp.get("turn_errored", False):
        return "red"
    return "grey"

# Layout builders (12)
def column(children = [], gap = 8, padding = 0, align = "stretch", key = None):
    return _node("column", {"gap": gap, "padding": padding, "align": align}, children, key)

def row(children = [], gap = 8, padding = 0, align = "center", justify = "start", key = None):
    return _node("row", {"gap": gap, "padding": padding, "align": align, "justify": justify}, children, key)

def stack(children = [], align = "top_left", key = None):
    return _node("stack", {"align": align}, children, key)

def split(first, second, direction = "horizontal", ratio = 0.5, min_first = 180, min_second = 180, key = None):
    return _node("split", {"direction": direction, "ratio": ratio, "min_first": min_first, "min_second": min_second}, [first, second], key)

def grid(children = [], columns = 2, gap = 12, key = None):
    return _node("grid", {"columns": columns, "gap": gap}, children, key)

def scroll(child, row_height = 0, total_rows = 0, viewport_rows = 0, follow = False, key = None):
    return _node("scroll", {"row_height": row_height, "total_rows": total_rows, "viewport_rows": viewport_rows, "follow": bool(follow)}, [child] if child != None else [], key)

def card(title = "", body = None, footer = None, tone = "neutral", outline = False, key = None):
    ch = []
    if body != None:
        ch.append(body)
    if footer != None:
        ch.append(footer)
    return _node("card", {"title": title, "tone": tone, "outline": bool(outline), "has_footer": footer != None}, ch, key)

def section(title, child, subtitle = "", right = None, key = None):
    ch = [child] if child != None else []
    if right != None:
        ch.append(right)
    return _node("section", {"title": title, "subtitle": subtitle, "has_right": right != None}, ch, key)

def collapsible(title, child, expanded = False, key = None):
    return _node("collapsible", {"title": title, "expanded": bool(expanded)}, [child] if child != None else [], key)

def tabs(items = [], active_id = "", group_order = [], on_select = None, key = None):
    props = {"items": list(items), "active_id": active_id, "group_order": list(group_order)}
    if on_select != None:
        props["on_select"] = on_select
    return _node("tabs", props, [], key)

def modal(title, body, actions = [], open = True, dismiss_command = "ui.dismiss", key = None):
    return _node("modal", {"title": title, "actions": list(actions), "open": bool(open), "dismiss_command": dismiss_command}, [body] if body != None else [], key)

def toolbar(items = [], right = [], key = None):
    return _node("toolbar", {"left_count": len(items)}, list(items) + list(right), key)

# Content builders (7)
def text(value, role = "body", tone = "default", wrap = True, selectable = False, key = None):
    return _node("text", {"value": str(value), "role": role, "tone": tone, "wrap": bool(wrap), "selectable": bool(selectable)}, [], key)

def badge(label, tone = "neutral", key = None):
    return _node("badge", {"label": str(label), "tone": tone}, [], key)

def markdown(content, selectable = True, key = None):
    return _node("markdown", {"content": str(content), "selectable": bool(selectable)}, [], key)

def code_diff(title = "", hunks = [], unified = "", language = "diff", key = None):
    return _node("code_diff", {"title": title, "hunks": list(hunks), "unified": str(unified), "language": language}, [], key)

def kv_list(rows = [], compact = False, key = None):
    return _node("kv_list", {"rows": list(rows), "compact": bool(compact)}, [], key)

def data_table(columns = [], rows = [], row_height = 36, sort_by = "", sort_desc = False, selected_id = "", on_select = None, on_row_action = None, key = None):
    props = {"columns": list(columns), "rows": list(rows), "row_height": row_height, "sort_by": sort_by, "sort_desc": bool(sort_desc), "selected_id": selected_id}
    if on_select != None:
        props["on_select"] = on_select
    if on_row_action != None:
        props["on_row_action"] = on_row_action
    return _node("data_table", props, [], key)

def empty_state(title, detail = "", icon = "", primary_action = None, key = None):
    props = {"title": title, "detail": detail, "icon": icon}
    if primary_action != None:
        props["primary_action"] = primary_action
    return _node("empty_state", props, [], key)

# Telemetry & Slot builders (7)
def cursor_pip(state_or_inputs, label = "", size = "md", key = None):
    look = resolve_cursor_pip(state_or_inputs)
    return _node("cursor_pip", {"look": look, "label": label, "size": size}, [], key)

def resolve_knight_rider(lamps = 1, row_width = 0.0, cell_width = 17.3, gap = 4.2, max_width_fraction = 0.5):
    """Enforce R245: cap Knight Rider bar at <= 50% row width (no wrap) and compute grey +N overflow pill."""
    requested = max(1, int(lamps))
    frac = 0.5 if max_width_fraction == None else min(0.5, max(0.05, float(max_width_fraction)))
    visible = requested
    if row_width != None and float(row_width) > 0.0:
        budget = float(row_width) * frac
        pitch = float(cell_width) + float(gap)
        fits = int((max(0.0, budget) + float(gap) + 0.01) / pitch) if pitch > 0.0 else requested
        visible = max(1, min(requested, fits))
    overflow = max(0, requested - visible)
    pill = {"label": "+" + str(overflow), "tone": "muted", "count": overflow} if overflow > 0 else None
    return {
        "requested_lamps": requested,
        "visible_lamps": visible,
        "max_width_fraction": frac,
        "overflow_count": overflow,
        "overflow_pill": pill,
    }

def knight_rider(lamps = 1, active = False, sweep_hz = 1.0, glow = True, label = "", max_width_fraction = 0.5, row_width = 0.0, cell_width = 17.3, gap = 4.2, key = None):
    fit = resolve_knight_rider(lamps, row_width = row_width, cell_width = cell_width, gap = gap, max_width_fraction = max_width_fraction)
    props = {
        "lamps": fit["visible_lamps"],
        "requested_lamps": fit["requested_lamps"],
        "active": bool(active),
        "sweep_hz": sweep_hz,
        "glow": bool(glow),
        "label": label,
        "wrap": False,
        "max_width_fraction": fit["max_width_fraction"],
        "overflow_count": fit["overflow_count"],
        "overflow_tone": "muted",
        "overflow_pill": fit["overflow_pill"],
    }
    children = [badge("+" + str(fit["overflow_count"]), "muted")] if fit["overflow_count"] > 0 else []
    return _node("knight_rider", props, children, key)

def meter(value, max_value = 100, label = "", tone = "accent", show_percent = True, key = None):
    pct = int((float(value) * 100.0) / float(max_value)) if max_value > 0 else 0
    return _node("meter", {"value": value, "max_value": max_value, "percent": max(0, min(100, pct)), "label": label, "tone": tone, "show_percent": bool(show_percent)}, [], key)

def sparkline(values = [], label = "", tone = "accent", min_value = None, max_value = None, empty_text = "—", key = None):
    vals = list(values) if values != None else []
    return _node("sparkline", {"values": vals, "label": label, "tone": tone, "min_value": min_value, "max_value": max_value, "empty_text": empty_text}, [], key)

def log_stream(lines = [], follow = True, max_lines = 500, mono = True, key = None):
    return _node("log_stream", {"lines": list(lines), "follow": bool(follow), "max_lines": max_lines, "mono": bool(mono)}, [], key)

def terminal_slot(session_id, title = "", active = False, key = None):
    return _node("terminal_slot", {"session_id": str(session_id), "title": title, "active": bool(active)}, [], key)

def resolve_composer_prompt_state(value = "", caret = 0, selection_anchor = 0, focused = True, menu_open = False):
    """Enforce R248: suppress prompt focus, caret, and selection highlight while any menu/popup/modal is open, preserving draft positions for restore."""
    s_val = str(value)
    n = len(s_val)
    c_pos = max(0, min(n, int(caret)))
    a_pos = max(0, min(n, int(selection_anchor)))
    suppressed = bool(menu_open)
    active = bool(focused) and not suppressed
    has_sel = active and (a_pos != c_pos)
    sel_range = [min(a_pos, c_pos), max(a_pos, c_pos)] if has_sel else None
    return {
        "draft_caret": c_pos,
        "draft_selection_anchor": a_pos,
        "draft_focused": bool(focused),
        "menu_open": suppressed,
        "focused": active,
        "show_caret": active,
        "show_selection": has_sel,
        "caret": c_pos if active else None,
        "selection_range": sel_range,
    }

def composer(value = "", placeholder = "Type a message...", submit_action = None, hold_on_enter = True, disabled = False, attachments = [], caret = 0, selection_anchor = 0, focused = True, menu_open = False, key = None):
    st = resolve_composer_prompt_state(value = value, caret = caret, selection_anchor = selection_anchor, focused = focused, menu_open = menu_open)
    props = {
        "value": str(value),
        "placeholder": placeholder,
        "hold_on_enter": bool(hold_on_enter),
        "disabled": bool(disabled),
        "attachments": list(attachments),
        "draft_caret": st["draft_caret"],
        "draft_selection_anchor": st["draft_selection_anchor"],
        "draft_focused": st["draft_focused"],
        "menu_open": st["menu_open"],
        "focused": st["focused"],
        "show_caret": st["show_caret"],
        "show_selection": st["show_selection"],
        "caret": st["caret"],
        "selection_range": st["selection_range"],
    }
    if submit_action != None:
        props["submit_action"] = submit_action
    return _node("composer", props, [], key)

# Control builders (6)
def button(label, on_press, variant = "default", disabled = False, icon = "", size = "md", key = None):
    return _node("button", {"label": str(label), "action": on_press, "variant": variant, "disabled": bool(disabled), "icon": icon, "size": size}, [], key)

def toggle(label, checked, on_toggle, disabled = False, key = None):
    return _node("toggle", {"label": str(label), "checked": bool(checked), "action": on_toggle, "disabled": bool(disabled)}, [], key)

def segmented(options = [], selected = "", action_command = "", key = None):
    return _node("segmented", {"options": list(options), "selected": selected, "action_command": action_command}, [], key)

def select(label, options = [], selected = "", action_command = "", open = False, key = None):
    return _node("select", {"label": label, "options": list(options), "selected": selected, "action_command": action_command, "open": bool(open)}, [], key)

def _has_open_overlay_node(root):
    if type(root) != "dict":
        return False
    work = [root]
    for _ in range(2048):
        if not work:
            return False
        node = work.pop()
        if type(node) != "dict":
            continue
        ntype = node.get("type", "")
        np = node.get("props", {})
        if ntype == "modal" and np.get("open", False):
            return True
        if ntype == "select" and np.get("open", False):
            return True
        if np.get("menu_open", False) and ntype != "composer":
            return True
        for ch in node.get("children", []):
            work.append(ch)
    return False

def suppress_prompt_for_overlay(root, suppress = True):
    """Iteratively updates any composer widget in `root` to suppress (or restore) focus, caret, and selection highlight per R248."""
    if type(root) != "dict":
        return root
    stack = [(root, False)]
    built = []
    for _ in range(4096):
        if not stack:
            return built[-1] if built else root
        cur, visited = stack.pop()
        if type(cur) != "dict":
            built.append(cur)
            continue
        chs = cur.get("children", [])
        if not visited:
            stack.append((cur, True))
            for idx in range(len(chs) - 1, -1, -1):
                stack.append((chs[idx], False))
        else:
            n_ch = len(chs)
            new_chs = []
            if n_ch > 0:
                start = len(built) - n_ch
                new_chs = built[start:]
                built = built[:start]
            props = dict(cur.get("props", {}))
            if cur.get("type") == "composer":
                st = resolve_composer_prompt_state(
                    value = props.get("value", ""),
                    caret = props.get("draft_caret", 0),
                    selection_anchor = props.get("draft_selection_anchor", 0),
                    focused = props.get("draft_focused", True),
                    menu_open = bool(suppress),
                )
                for k, v in st.items():
                    props[k] = v
            rebuilt = {"type": cur.get("type", ""), "props": props, "children": new_chs}
            if "key" in cur and cur["key"]:
                rebuilt["key"] = cur["key"]
            built.append(rebuilt)
    fail("suppress_prompt_for_overlay: widget tree exceeds traversal bound")

def text_input(label = "", value = "", placeholder = "", action_command = "", multiline = False, key = None):
    return _node("text_input", {"label": label, "value": str(value), "placeholder": placeholder, "action_command": action_command, "multiline": bool(multiline)}, [], key)

def search_input(value = "", placeholder = "Search...", action_command = "", key = None):
    return _node("search_input", {"value": str(value), "placeholder": placeholder, "action_command": action_command}, [], key)

def surface(id, title, icon = "", watches = [], commands = [], theme_overrides = {}, root = None):
    if type(id) != "string" or not id or type(title) != "string" or not title:
        fail("ui.surface requires non-empty id and title")
    effective_root = root if root != None else column([])
    if _has_open_overlay_node(effective_root):
        effective_root = suppress_prompt_for_overlay(effective_root, True)
    s = {
        "kind": "surface",
        "id": id,
        "title": title,
        "icon": icon,
        "watches": list(watches),
        "commands": list(commands),
        "theme_overrides": dict(theme_overrides),
        "root": effective_root,
    }
    res = validate_surface(s)
    if not res["ok"]:
        fail("invalid surface " + id + ": " + res["error"])
    return s

def _check_serializable(val):
    stack_vals = [val]
    for _ in range(4096):
        if not stack_vals:
            return {"ok": True}
        cur = stack_vals.pop()
        t = type(cur)
        if t in ["NoneType", "bool", "int", "float", "string"]:
            continue
        if t in ["list", "tuple"]:
            for x in cur:
                stack_vals.append(x)
            continue
        if t == "dict":
            for k, v in cur.items():
                if type(k) != "string":
                    return {"ok": False, "error": "dict keys must be strings, got " + str(type(k))}
                stack_vals.append(v)
            continue
        return {"ok": False, "error": "non-serializable value of type " + t}
    return {"ok": False, "error": "widget tree exceeds traversal bound"}

def validate_surface(surf):
    if type(surf) != "dict" or surf.get("kind") != "surface":
        return {"ok": False, "error": "not a surface"}
    ser = _check_serializable(surf)
    if not ser["ok"]:
        return ser
    overlay_open = _has_open_overlay_node(surf["root"])
    seen_keys = {}
    ephemeral = []
    work = [surf["root"]]
    for _ in range(2048):
        if not work:
            return {"ok": True, "ephemeral_keys": ephemeral}
        node = work.pop()
        if type(node) != "dict" or node.get("type") not in ALL_WIDGET_TYPES:
            return {"ok": False, "error": "unknown widget node: " + str(node)}
        if node.get("type") == "knight_rider":
            np = node.get("props", {})
            mw = np.get("max_width_fraction", 0.5)
            if mw == None or float(mw) <= 0.0 or float(mw) > 0.5:
                return {"ok": False, "error": "R245 violation: knight_rider max_width_fraction must be in (0, 0.5]"}
            if np.get("wrap", False):
                return {"ok": False, "error": "R245 violation: knight_rider must not wrap"}
        if node.get("type") == "composer":
            np = node.get("props", {})
            if overlay_open or np.get("menu_open", False):
                if np.get("show_caret", False) or np.get("show_selection", False) or np.get("focused", False):
                    return {"ok": False, "error": "R248 violation: composer must suppress focus, caret, and selection highlight while a modal or menu is open"}
        k = node.get("key", "")
        if k:
            if k in seen_keys:
                return {"ok": False, "error": "duplicate widget key: " + k}
            seen_keys[k] = True
            ephemeral.append(k)
        for ch in node.get("children", []):
            work.append(ch)
    return {"ok": False, "error": "surface widget tree too deep"}

def ephemeral_keys(surf):
    res = validate_surface(surf)
    return res.get("ephemeral_keys", []) if res["ok"] else []

def surface_matches_watch(surf, mutated_key):
    if type(surf) != "dict" or type(mutated_key) != "string":
        return False
    for w in surf.get("watches", []):
        if type(w) == "string" and w and mutated_key.startswith(w):
            return True
    return False

ui = struct(
    surface = surface,
    action = action,
    command = command,
    resolve_cursor_pip = resolve_cursor_pip,
    resolve_knight_rider = resolve_knight_rider,
    resolve_composer_prompt_state = resolve_composer_prompt_state,
    suppress_prompt_for_overlay = suppress_prompt_for_overlay,
    validate_surface = validate_surface,
    ephemeral_keys = ephemeral_keys,
    surface_matches_watch = surface_matches_watch,
    column = column,
    row = row,
    stack = stack,
    split = split,
    grid = grid,
    scroll = scroll,
    card = card,
    section = section,
    collapsible = collapsible,
    tabs = tabs,
    modal = modal,
    toolbar = toolbar,
    text = text,
    badge = badge,
    markdown = markdown,
    code_diff = code_diff,
    kv_list = kv_list,
    data_table = data_table,
    empty_state = empty_state,
    cursor_pip = cursor_pip,
    knight_rider = knight_rider,
    meter = meter,
    sparkline = sparkline,
    log_stream = log_stream,
    terminal_slot = terminal_slot,
    composer = composer,
    button = button,
    toggle = toggle,
    segmented = segmented,
    select = select,
    text_input = text_input,
    search_input = search_input,
)

def test_all_widget_builders_and_r239():
    cmd = ui.command("test.act", "Run Action", "Command+R", "general")
    act = ui.action("test.act", {"id": "c1"})
    nodes = [
        ui.column([ui.text("hello"), ui.badge("ok", "success")]),
        ui.row([ui.markdown("**md**"), ui.empty_state("empty", "none")]),
        ui.stack([ui.kv_list([{"label": "k", "value": "v"}])]),
        ui.split(ui.code_diff("diff", unified = "+x"), ui.log_stream(["line1"]), key = "main.split"),
        ui.grid([ui.meter(50, 100), ui.sparkline([1, 2, 3])], columns = 2),
        ui.scroll(ui.data_table([{"id": "c"}], [{"id": "c"}], row_height = 36, key = "tbl"), row_height = 36, key = "scr"),
        ui.card("card", ui.knight_rider(lamps = 3, active = True), key = "crd"),
        ui.section("sec", ui.collapsible("col", ui.terminal_slot("t1"), expanded = True, key = "col")),
        ui.tabs([{"id": "sprint", "title": "Dashboard"}], active_id = "sprint", key = "tabs"),
        ui.modal("confirm", ui.text("sure?"), actions = [act], open = False),
        ui.toolbar([ui.search_input("", action_command = "find")], [ui.button("Go", act)]),
        ui.toggle("Auto", True, act),
        ui.segmented(["a", "b"], "a", "seg"),
        ui.select("Tier", ["pro", "heavy"], "pro", "tier"),
        ui.text_input("Name", "emma", action_command = "set"),
        ui.composer("", submit_action = act),
        ui.cursor_pip({"open_turn": False, "queued_prompts": False}, key = "pip.idle"),
    ]
    surf = ui.surface("test.all", "Test All", "grid", ["test/"], [cmd], {}, ui.column(nodes))
    v = validate_surface(surf)
    if not v["ok"]:
        fail("surface invalid: " + v["error"])
    if len(ALL_WIDGET_TYPES) != 32:
        fail("expected 32 semantic widgets")
    if "main.split" not in ephemeral_keys(surf) or "tbl" not in ephemeral_keys(surf):
        fail("missing ephemeral keys")
    # R239 precedence checks: never grey when any wait is pending
    for sig in WAIT_SIGNAL_FIELDS:
        if ui.resolve_cursor_pip({sig: True, "held": True}) != "pulse_blue":
            fail("R239 violation for " + sig)
    if ui.resolve_cursor_pip({"child_agents": 2}) != "pulse_blue":
        fail("R239 violation for child_agents")
    if ui.resolve_cursor_pip({"goal": "/check ci"}) != "pulse_blue":
        fail("R239 violation for goal")
    if ui.resolve_cursor_pip({"held": True}) != "red":
        fail("expected red when held without wait")
    if ui.resolve_cursor_pip({"credits_out": True, "open_turn": True}) != "none":
        fail("expected none when credits_out")
    if ui.resolve_cursor_pip({}) != "grey":
        fail("expected grey when completely idle")

def test_knight_rider_r245_and_empty_sparkline():
    # R245: <= 50% width cap (200 * 0.5 = 100pt -> 4 lamps at 21.5pt pitch), no wrap, grey +N pill to right.
    kr = ui.knight_rider(lamps = 20, active = True, max_width_fraction = 0.8, row_width = 200.0, key = "kr.wide")
    if kr["props"]["max_width_fraction"] != 0.5 or kr["props"]["wrap"]:
        fail("R245 violated: expected max_width_fraction=0.5 and wrap=False, got " + str(kr["props"]))
    if kr["props"]["lamps"] != 4 or kr["props"]["overflow_count"] != 16:
        fail("R245 expected 4 visible lamps and +16 overflow, got " + str(kr["props"]))
    if len(kr["children"]) != 1 or kr["children"][0]["type"] != "badge" or kr["children"][0]["props"]["label"] != "+16" or kr["children"][0]["props"]["tone"] != "muted":
        fail("R245 expected muted grey +16 pill to the right, got " + str(kr["children"]))

    # validate_surface must reject over-50% or wrapping knight_rider nodes
    bad_kr = {"type": "knight_rider", "props": {"lamps": 5, "max_width_fraction": 0.75, "wrap": False}, "children": []}
    bad_surf = {"kind": "surface", "id": "bad.kr", "title": "Bad", "watches": [], "commands": [], "theme_overrides": {}, "root": bad_kr}
    if validate_surface(bad_surf)["ok"]:
        fail("expected validate_surface to reject knight_rider max_width_fraction > 0.5")
    wrap_kr = {"type": "knight_rider", "props": {"lamps": 5, "max_width_fraction": 0.5, "wrap": True}, "children": []}
    wrap_surf = {"kind": "surface", "id": "wrap.kr", "title": "Wrap", "watches": [], "commands": [], "theme_overrides": {}, "root": wrap_kr}
    if validate_surface(wrap_surf)["ok"]:
        fail("expected validate_surface to reject wrapping knight_rider")

    sp_empty = ui.sparkline([], label = "judge_pass_%", empty_text = "—")
    if sp_empty["props"]["values"] != [] or sp_empty["props"]["empty_text"] != "—":
        fail("expected empty sparkline values=[] and empty_text='—'")


def test_composer_r248_menu_suppression_and_restore():
    # Active composer with non-empty selection draws both caret and selection range.
    comp = ui.composer("ship v2 parity", caret = 14, selection_anchor = 5, focused = True, menu_open = False, key = "chat.prompt")
    if not comp["props"]["focused"] or not comp["props"]["show_caret"] or not comp["props"]["show_selection"]:
        fail("expected active composer to show focus, caret, and selection: " + str(comp["props"]))
    if comp["props"]["selection_range"] != [5, 14] or comp["props"]["caret"] != 14:
        fail("expected selection_range=[5, 14] and caret=14, got " + str(comp["props"]))

    # Opening any modal or select popup in a surface automatically suppresses composer caret & selection while keeping draft positions!
    with_modal = ui.surface(
        "test.r248.modal",
        "Modal Open",
        root = ui.column([comp, ui.modal("Session Menu", ui.text("Switch session"), open = True, key = "sess.menu")]),
    )
    suppressed_comp = with_modal["root"]["children"][0]["props"]
    if suppressed_comp["focused"] or suppressed_comp["show_caret"] or suppressed_comp["show_selection"] or suppressed_comp["caret"] != None or suppressed_comp["selection_range"] != None:
        fail("R248 violated: open modal must suppress composer focus, caret, and selection: " + str(suppressed_comp))
    if suppressed_comp["draft_caret"] != 14 or suppressed_comp["draft_selection_anchor"] != 5:
        fail("R248 must preserve draft_caret and draft_selection_anchor while suppressed")

    # Restoring after overlay dismissal brings back focus, caret=14, and selection_range=[5, 14].
    restored = ui.suppress_prompt_for_overlay(with_modal["root"]["children"][0], False)["props"]
    if not restored["focused"] or not restored["show_caret"] or not restored["show_selection"] or restored["caret"] != 14 or restored["selection_range"] != [5, 14]:
        fail("R248 failed to restore composer caret and selection on dismissal: " + str(restored))

    # Raw un-suppressed composer under an open modal must be rejected by validate_surface!
    raw_bad = {
        "kind": "surface",
        "id": "bad.r248",
        "title": "Bad R248",
        "watches": [],
        "commands": [],
        "theme_overrides": {},
        "root": {"type": "column", "props": {"gap": 4, "padding": 0, "align": "stretch"}, "children": [comp, ui.modal("Menu", ui.text("x"), open = True)]},
    }
    if validate_surface(raw_bad)["ok"]:
        fail("expected validate_surface to reject composer showing caret/selection while modal is open")
