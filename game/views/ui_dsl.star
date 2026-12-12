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
DEFAULT_MAX_SUBAGENTS = 1024
MOST_MAX_SUBAGENTS = 1024
MUSE_MOST_CAPACITY = 64
MAX_CHILD_LABELS = 1024
MAX_CHILD_AGENTS = 4096
MAX_ACTIVE_AGENTS = MAX_CHILD_AGENTS + 1
MAX_KNIGHT_RIDER_FRACTION = 2.0 / 3.0
_HIDDEN_TOOL_PFX = ("Agent:", "SendMessage:", "mcp__nexus__nexus_bus_send:", "nexus_bus_send:")
_EFFORT_ORDER = ["none", "minimal", "low", "medium", "high", "xhigh", "max"]
def clamp_child_agents(child_agents):
    return max(0, min(MAX_CHILD_AGENTS, int(child_agents)))

ACTIVE_TRYING_FIELDS = [
    "open_turn",
    "driver_starting",
    "harness_busy",
    "queued_prompts",
    "queued_continuations",
    "queued_wakeable_bus",
]
PASSIVE_WAIT_FIELDS = [
    "pending_self_wake",
    "wake_retry_pending",
    "pending_nexus_own",
    "pending_ssh_job",
]
WAIT_SIGNAL_FIELDS = ACTIVE_TRYING_FIELDS + ["recovery_owed"] + PASSIVE_WAIT_FIELDS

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
    """Enforce R239 cursor precedence & v1.0.44 (453d6804): passive waits yield to Out of credits when credits_out=True."""
    if type(state_or_inputs) == "string":
        s = state_or_inputs
        if s in ["pulse_blue", "grey", "red", "outline", "none"]:
            return s
        return "grey"
    inp = state_or_inputs if type(state_or_inputs) == "dict" else {}
    if inp.get("link_lost", False):
        return "outline"
    credits_out = bool(inp.get("credits_out", False))
    trying = bool(inp.get("optimistic_sending", False)) or bool(inp.get("child_agents", 0) > 0)
    if not trying:
        for k in ACTIVE_TRYING_FIELDS:
            if inp.get(k, False):
                trying = True
                break
    if not trying and not credits_out and bool(inp.get("recovery_owed", False)):
        trying = True
    passive = False
    if not trying and not credits_out:
        passive = bool(str(inp.get("goal", "")).strip())
        if not passive:
            for k in PASSIVE_WAIT_FIELDS:
                if inp.get(k, False):
                    passive = True
                    break
    if trying or passive:
        return "pulse_blue"
    if inp.get("held", False) or inp.get("broken_config", False) or inp.get("crashed", False) or inp.get("turn_errored", False):
        return "red"
    if credits_out:
        return "none"
    return "grey"

def shows_out_of_credits(state_or_inputs):
    """v1.0.44 (453d6804): hide Out-of-credits bubble while trying (pulse_blue); show for rest/passive waits/broken while out."""
    if type(state_or_inputs) != "dict":
        return False
    if not bool(state_or_inputs.get("credits_out", False)):
        return False
    return resolve_cursor_pip(state_or_inputs) != "pulse_blue"

def short_agent_model_name(name):
    """v1.0.44 (78d29433): format short /agents model display name matching server/conversation.star."""
    s = str(name)
    if s.endswith("[1m]"):
        s = s[:-4]
    if not s.startswith("claude-"):
        return s
    parts = s[len("claude-"):].split("-")
    words = [p.capitalize() for p in parts if p and not p.isdigit()]
    nums = [p for p in parts if p.isdigit() and len(p) < 8]
    return " ".join(words + ([".".join(nums)] if nums else []))

def _clean_choice(v):
    s = str(v) if v != None else ""
    return "" if s in ["default", "selected"] else s

def _is_alpha_str(s):
    if not s:
        return False
    for ch in s.elems():
        if not ((ch >= "a" and ch <= "z") or (ch >= "A" and ch <= "Z")):
            return False
    return True

def format_agents_table(total_agents, child_count = 0, parent_model = "", parent_effort = "", child_runs = [], catalog = {}, harness = ""):
    """v1.0.44 (78d29433): render /agents Markdown table with catalog/prefix resolution and >1024 overflow handling."""
    unknown = "—"
    total = min(max(0, int(total_agents)), MAX_ACTIVE_AGENTS)
    if total == 0:
        return "No agents at work"
    cat = catalog if type(catalog) == "dict" else {}
    models_obj = cat.get("models", {}) if type(cat.get("models")) == "dict" else {}
    raw_order = cat.get("order", list(models_obj.keys()))
    order = [str(m) for m in raw_order if str(m) and str(m) != "default"]
    defaults = cat.get("default_efforts", {}) if type(cat.get("default_efforts")) == "dict" else {}
    resolved = cat.get("resolved", {}) if type(cat.get("resolved")) == "dict" else {}

    p_model = _clean_choice(parent_model)
    p_effort = _clean_choice(parent_effort)
    if not p_model and order:
        p_model = order[0]
    if p_model and order and (p_model not in models_obj) and _is_alpha_str(p_model):
        pfx = p_model + "-"
        for cand in order:
            if cand.startswith(pfx):
                p_model = cand
                break
    if not p_effort and p_model:
        p_effort = _clean_choice(defaults.get(p_model, ""))
        if not p_effort and harness == "muse" and p_model.startswith("muse-"):
            p_effort = "high"

    children_n = min(max(0, int(child_count)), total)
    parents_n = total - children_n
    runs = list(child_runs)[:MAX_CHILD_LABELS]

    rows = {}
    levels = []
    def _add(raw_m, raw_e):
        m = str(raw_m) if raw_m != None else ""
        if m == "default" and order:
            m = order[0]
        e = str(raw_e) if raw_e != None else ""
        if m and not e:
            e = _clean_choice(defaults.get(m, ""))
        disp = short_agent_model_name(resolved.get(m, m)) if m else unknown
        lv = e if e else unknown
        if disp not in rows:
            rows[disp] = {}
        rows[disp][lv] = rows[disp].get(lv, 0) + 1
        if lv not in levels:
            levels.append(lv)

    for _ in range(parents_n):
        _add(p_model, p_effort)
    for i in range(children_n):
        if i < len(runs) and type(runs[i]) == "dict":
            _add(runs[i].get("model", ""), runs[i].get("effort", ""))
        else:
            _add("", "")

    known = [lv for lv in levels if lv != unknown]
    columns = []
    if known:
        columns = [lv for lv in _EFFORT_ORDER if lv in known] + sorted([lv for lv in known if lv not in _EFFORT_ORDER])
        if unknown in levels:
            columns.append(unknown)

    def _row_sum(d):
        s = 0
        for v in d.values():
            s += v
        return s

    names = sorted(rows.keys(), key = lambda n: (-_row_sum(rows[n]), n))
    lines = [
        "| " + " | ".join(["Model", "Agents"] + columns) + " |",
        "|" + "|".join([":--", ":-:"] + [":-:" for _ in columns]) + "|",
    ]
    for name in names:
        cnts = rows[name]
        cells = [name, str(_row_sum(cnts))] + [str(cnts[lv]) if cnts.get(lv, 0) else "" for lv in columns]
        lines.append("| " + " | ".join(cells) + " |")
    totals = []
    for lv in columns:
        t = 0
        for n in names:
            t += rows[n].get(lv, 0)
        totals.append(t)
    lines.append("| " + " | ".join(["**Total**", "==**" + str(total) + "**=="] + ["**" + str(x) + "**" if x else "" for x in totals]) + " |")
    return "\n".join(lines)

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

def _is_finite_num(v):
    if type(v) == "int":
        return True
    if type(v) == "float":
        return str(v) not in ["nan", "-nan", "inf", "-inf"] and v >= -1e300 and v <= 1e300
    return False

def resolve_knight_rider(lamps = 1, row_width = 0.0, cell_width = 17.3, gap = 4.2, max_width_fraction = MAX_KNIGHT_RIDER_FRACTION, person_max_percent = 50.0, badge_width = 0.0):
    """R246 + Aurora ceiling: cap active agents at 4097 (4096 children + parent), bar at <= 2/3 width + +N pill room."""
    requested = max(1, min(MAX_ACTIVE_AGENTS, int(lamps))) if _is_finite_num(lamps) else 1
    frac = MAX_KNIGHT_RIDER_FRACTION if (max_width_fraction == None or not _is_finite_num(max_width_fraction)) else min(MAX_KNIGHT_RIDER_FRACTION, max(0.05, float(max_width_fraction)))
    visible, above, rw = requested, False, (0.0 if (row_width == None or not _is_finite_num(row_width)) else float(row_width))
    if rw > 0.0:
        budget, beside = rw * frac, rw * max(0.0, min(100.0, 100.0 - float(person_max_percent))) / 100.0
        cw, gp = float(cell_width), float(gap)
        pitch = cw + gp
        plain = max(1, min(requested, int((max(0.0, budget) + gp + 0.01) / pitch) if pitch > 0.0 else requested))
        if requested <= plain:
            visible = requested
            above = (visible * cw + (visible - 1) * gp) > beside + 0.01
        else:
            visible = plain
            for _ in range(2):
                ov = max(1, requested - visible)
                bw = float(badge_width) if badge_width > 0.0 else max(28.0, len("+" + str(ov)) * 9.0 + 12.0)
                visible = max(1, min(requested, int((max(0.0, budget - bw - gp) + gp + 0.01) / pitch) if pitch > 0.0 else requested))
            ov = requested - visible
            bw = float(badge_width) if badge_width > 0.0 else max(28.0, len("+" + str(ov)) * 9.0 + 12.0)
            above = (visible * cw + (visible - 1) * gp + bw + gp) > beside + 0.01
    overflow = max(0, requested - visible)
    pill = {"label": "+" + str(overflow), "tone": "muted", "count": overflow} if overflow > 0 else None
    return {"requested_lamps": requested, "visible_lamps": visible, "max_width_fraction": frac, "overflow_count": overflow, "overflow_pill": pill, "above": above}

def knight_rider(lamps = 1, active = False, sweep_hz = 1.0, glow = True, label = "", max_width_fraction = MAX_KNIGHT_RIDER_FRACTION, row_width = 0.0, cell_width = 17.3, gap = 4.2, key = None):
    fit = resolve_knight_rider(lamps, row_width = row_width, cell_width = cell_width, gap = gap, max_width_fraction = max_width_fraction)
    props = {
        "lamps": fit["visible_lamps"], "requested_lamps": fit["requested_lamps"], "active": bool(active), "sweep_hz": sweep_hz,
        "glow": bool(glow), "label": label, "wrap": False, "above": fit["above"], "max_width_fraction": fit["max_width_fraction"],
        "overflow_count": fit["overflow_count"], "overflow_tone": "muted", "overflow_pill": fit["overflow_pill"],
    }
    children = [badge("+" + str(fit["overflow_count"]), "muted")] if fit["overflow_count"] > 0 else []
    return _node("knight_rider", props, children, key)

def meter(value, max_value = 100, label = "", tone = "accent", show_percent = True, key = None):
    if _is_finite_num(value) and _is_finite_num(max_value) and float(max_value) > 0.0:
        ratio = float(value) / float(max_value)
        clamped = max(0.0, min(1.0, ratio))
        pct = int(clamped * 100.0)
    else:
        pct = 0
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
    props = {"value": str(value), "placeholder": placeholder, "hold_on_enter": bool(hold_on_enter), "disabled": bool(disabled), "attachments": list(attachments)}
    props.update(resolve_composer_prompt_state(value = value, caret = caret, selection_anchor = selection_anchor, focused = focused, menu_open = menu_open))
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
        if type(np) == "dict":
            if ntype == "modal" and np.get("open", False):
                return True
            if ntype == "select" and np.get("open", False):
                return True
            if np.get("menu_open", False) and ntype != "composer":
                return True
        kids = node.get("children", [])
        if type(kids) == "list":
            for ch in kids:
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
    if "root" not in surf:
        return {"ok": False, "error": "surface missing root"}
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
        np = node.get("props", {})
        if type(np) != "dict":
            return {"ok": False, "error": "widget props must be a dict"}
        if node.get("type") == "knight_rider":
            mw = np.get("max_width_fraction", MAX_KNIGHT_RIDER_FRACTION)
            if not _is_finite_num(mw) or float(mw) <= 0.0 or float(mw) > MAX_KNIGHT_RIDER_FRACTION + 1e-6:
                return {"ok": False, "error": "R246 violation: knight_rider max_width_fraction must be in (0, 2/3]"}
            rl = np.get("requested_lamps", 1)
            if not _is_finite_num(rl) or int(rl) < 1 or int(rl) > MAX_ACTIVE_AGENTS:
                return {"ok": False, "error": "Aurora ceiling: knight_rider requested_lamps out of bounds [1, 4097]"}
            if np.get("wrap", False):
                return {"ok": False, "error": "R246 violation: knight_rider must not wrap"}
        if node.get("type") == "composer":
            if overlay_open or np.get("menu_open", False):
                if np.get("show_caret", False) or np.get("show_selection", False) or np.get("focused", False):
                    return {"ok": False, "error": "R248 violation: composer must suppress focus, caret, and selection highlight while a modal or menu is open"}
        k = node.get("key", "")
        if k:
            if k in seen_keys:
                return {"ok": False, "error": "duplicate widget key: " + k}
            seen_keys[k] = True
            ephemeral.append(k)
        kids = node.get("children", [])
        if type(kids) != "list":
            return {"ok": False, "error": "widget children must be a list"}
        for ch in kids:
            work.append(ch)
    return {"ok": False, "error": "surface widget tree too deep"}

def ephemeral_keys(surf):
    res = validate_surface(surf)
    return res.get("ephemeral_keys", []) if res["ok"] else []

def _asks_question(text):
    lines = [ln.strip() for ln in str(text).strip().splitlines() if ln.strip()]
    if not lines:
        return False
    ln = lines[-1]
    for _ in range(8):
        changed = False
        for c in ("**", "__", "*", "_", "`", "\"", "'", ")", "]", "”", "’"):
            if ln.endswith(c):
                ln = ln[:-len(c)].rstrip()
                changed = True
                break
        if not changed:
            break
    return ln.endswith("?") or ln.endswith("？")

def filter_transcript_entries(entries, hide_mode = True, peer_talk = "show", kinds = ["tool", "bus"], notice_fragments = [], busy = False, growing_peer = False):
    """v1.0.42 hide mode (8e89e925): stock peer_talk='show' keeps peer AI prose visible while hiding Bus/Tool."""
    folds = bool(hide_mode) and peer_talk == "fold"
    out = []
    for i, e in enumerate(entries):
        kind, txt = e.get("kind", "ai"), str(e.get("text", ""))
        if kind == "tool" and any([txt.startswith(p) for p in _HIDDEN_TOOL_PFX]):
            continue
        if folds and e.get("peer", False):
            if kind != "ai" or not _asks_question(txt):
                continue
            if i + 1 < len(entries):
                nxt = entries[i + 1]
                if nxt.get("kind", "") != "bus" and nxt.get("peer", False):
                    continue
            elif busy or growing_peer:
                continue
        elif hide_mode and not (e.get("answer", False) or e.get("compaction", False) or kind in ["ai", "person"]):
            if kind in kinds or (kind == "notice" and any([f and f in txt for f in notice_fragments])):
                continue
        out.append(e)
    return out

def layout_transcript_items(entries, hide_mode = True, peer_talk = "show", kinds = ["tool", "bus"], notice_fragments = [], busy = False, growing_peer = False, growing_text = "", line_pitch = 39.76, entry_gap = 44.8, column_width = 600.0, known_layout = None):
    """v1.0.43 (bf4c8464): keep adjacent AI reply paragraph spacing (line_pitch) identical in both hide modes and backfill single-entry cross-mode heights."""
    vis = list(filter_transcript_entries(entries, hide_mode, peer_talk, kinds, notice_fragments, busy, growing_peer))
    folds = bool(hide_mode) and peer_talk == "fold"
    if growing_text and not (folds and growing_peer):
        vis.append({"id": "__growing__", "kind": "ai", "text": str(growing_text), "growing": True, "height": 0.0})
    items = []
    for i, e in enumerate(vis):
        kind = e.get("kind", "ai")
        prev_kind = vis[i - 1].get("kind", "ai") if i > 0 else ""
        # Never gate continues_reply on hide_mode: adjacent visible AI entries (and live growing AI reply) always read as one reply.
        continues = (i > 0 and kind == "ai" and prev_kind == "ai")
        gap_above = 0.0 if i == 0 else (float(line_pitch) if continues else float(entry_gap))
        h = float(e.get("height", 0.0))
        items.append({
            "id": e.get("id", i),
            "kind": kind,
            "entry_count": int(e.get("entry_count", 1)),
            "piece_count": int(e.get("piece_count", 1)),
            "continues_reply": continues,
            "growing": bool(e.get("growing", False)),
            "gap_above": gap_above,
            "height": max(0.0, h),
            "text": str(e.get("text", "")),
        })

    if type(known_layout) == "dict":
        kw = float(known_layout.get("width", 0.0))
        cw = float(column_width)
        if cw < 1.0 or kw < 1.0 or abs(cw - kw) < 1.0:
            known_items = known_layout.get("items", [])
            known_by_id = {}
            for j, ki in enumerate(known_items):
                if int(ki.get("entry_count", 1)) == 1 and int(ki.get("piece_count", 1)) == 1 and float(ki.get("height", 0.0)) > 0.0:
                    known_by_id[ki.get("id")] = j
            shorter = max(0.0, float(entry_gap) - float(line_pitch))
            for m, it in enumerate(items):
                if it["height"] > 0.0 or it["entry_count"] != 1 or it["piece_count"] != 1 or it["kind"] == "tool":
                    continue
                j = known_by_id.get(it["id"], -1)
                if j >= 0:
                    ki = known_items[j]
                    known_short = (j + 1 < len(known_items)) and bool(known_items[j + 1].get("continues_reply", False))
                    item_short = (m + 1 < len(items)) and bool(items[m + 1].get("continues_reply", False))
                    adj_h = float(ki["height"]) + (shorter if known_short else 0.0) - (shorter if item_short else 0.0)
                    it["height"] = max(0.0, adj_h)

    y = 0.0
    laid = []
    for i, it in enumerate(items):
        if i > 0:
            y += it["gap_above"]
        top = y
        y += it["height"]
        entry_out = dict(it)
        entry_out["top"] = top
        entry_out["bottom"] = y
        laid.append(entry_out)
    return {
        "width": float(column_width),
        "hide_mode": bool(hide_mode),
        "total_height": y,
        "items": laid,
    }

def anchor_scroll_for_hide_toggle(prev_layout, next_layout, scroll_y, viewport_h, pinned_to_bottom = False):
    """v1.0.43 (bf4c8464): preserve exact scroll offset when toggling Cmd+H at foot or scrolled up."""
    next_max = max(0.0, float(next_layout.get("total_height", 0.0)) - max(0.0, float(viewport_h)))
    next_items = next_layout.get("items", [])
    if pinned_to_bottom or not next_items:
        return next_max
    prev_items = prev_layout.get("items", [])
    anchor = None
    for it in prev_items:
        if float(it.get("bottom", 0.0)) > float(scroll_y):
            anchor = it
            break
    if anchor == None:
        return next_max
    into = float(scroll_y) - float(anchor.get("top", 0.0))
    anchor_id = anchor.get("id")
    for ni in next_items:
        if ni.get("id") == anchor_id:
            return max(0.0, min(next_max, float(ni["top"]) + into))
    # Fallback when anchor entry was hidden in next mode: land at first shown item after it.
    seen_ids = {}
    past_anchor = False
    for it in prev_items:
        if it.get("id") == anchor_id:
            past_anchor = True
        elif past_anchor:
            seen_ids[it.get("id")] = True
    for ni in next_items:
        if ni.get("id") in seen_ids:
            return max(0.0, min(next_max, float(ni["top"]) + into))
    return next_max

def surface_matches_watch(surf, mutated_key):
    if type(surf) != "dict" or type(mutated_key) != "string":
        return False
    for w in surf.get("watches", []):
        if type(w) == "string" and w and mutated_key.startswith(w):
            return True
    return False

ui = struct(
    surface = surface, action = action, command = command,
    DEFAULT_MAX_SUBAGENTS = DEFAULT_MAX_SUBAGENTS, MOST_MAX_SUBAGENTS = MOST_MAX_SUBAGENTS, MUSE_MOST_CAPACITY = MUSE_MOST_CAPACITY, MAX_CHILD_LABELS = MAX_CHILD_LABELS,
    MAX_CHILD_AGENTS = MAX_CHILD_AGENTS, MAX_ACTIVE_AGENTS = MAX_ACTIVE_AGENTS, clamp_child_agents = clamp_child_agents,
    ACTIVE_TRYING_FIELDS = ACTIVE_TRYING_FIELDS, PASSIVE_WAIT_FIELDS = PASSIVE_WAIT_FIELDS,
    resolve_cursor_pip = resolve_cursor_pip, shows_out_of_credits = shows_out_of_credits, resolve_knight_rider = resolve_knight_rider,
    short_agent_model_name = short_agent_model_name, format_agents_table = format_agents_table, filter_transcript_entries = filter_transcript_entries, layout_transcript_items = layout_transcript_items, anchor_scroll_for_hide_toggle = anchor_scroll_for_hide_toggle,
    resolve_composer_prompt_state = resolve_composer_prompt_state, suppress_prompt_for_overlay = suppress_prompt_for_overlay,
    validate_surface = validate_surface, ephemeral_keys = ephemeral_keys, surface_matches_watch = surface_matches_watch,
    column = column, row = row, stack = stack, split = split, grid = grid, scroll = scroll,
    card = card, section = section, collapsible = collapsible, tabs = tabs, modal = modal, toolbar = toolbar,
    text = text, badge = badge, markdown = markdown, code_diff = code_diff, kv_list = kv_list, data_table = data_table, empty_state = empty_state,
    cursor_pip = cursor_pip, knight_rider = knight_rider, meter = meter, sparkline = sparkline,
    log_stream = log_stream, terminal_slot = terminal_slot, composer = composer,
    button = button, toggle = toggle, segmented = segmented, select = select, text_input = text_input, search_input = search_input,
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
    if ui.resolve_cursor_pip({"credits_out": True, "open_turn": True}) != "pulse_blue" or ui.shows_out_of_credits({"credits_out": True, "open_turn": True}):
        fail("v1.0.43 TryingIsBlue: expected pulse_blue and hidden bubble when trying from out of credits")
    if ui.resolve_cursor_pip({"credits_out": True, "optimistic_sending": True}) != "pulse_blue" or ui.shows_out_of_credits({"credits_out": True, "optimistic_sending": True}):
        fail("v1.0.43 Frame-1 send: expected pulse_blue and hidden bubble on prompt press")
    if ui.resolve_cursor_pip({"credits_out": True}) != "none" or not ui.shows_out_of_credits({"credits_out": True}):
        fail("expected none and bubble shown when idle out of credits")
    if ui.resolve_cursor_pip({"credits_out": True, "crashed": True}) != "red" or not ui.shows_out_of_credits({"credits_out": True, "crashed": True}):
        fail("expected red and bubble shown when broken while out of credits")
    if ui.resolve_cursor_pip({}) != "grey":
        fail("expected grey when completely idle")

def test_knight_rider_r246_clamp_and_peer_talk():
    kr = ui.knight_rider(lamps = 20, active = True, max_width_fraction = 0.8, row_width = 200.0, key = "kr.wide")
    if abs(kr["props"]["max_width_fraction"] - (2.0 / 3.0)) > 1e-6 or kr["props"]["wrap"] or not kr["props"]["above"]:
        fail("R246 violated: " + str(kr["props"]))
    if kr["props"]["lamps"] != 4 or kr["props"]["overflow_count"] != 16 or kr["children"][0]["props"]["label"] != "+16":
        fail("R246 expected 4 lamps +16 pill within 2/3 width: " + str(kr))
    kr_cap = ui.knight_rider(lamps = 999999, active = True, row_width = 600.0, key = "kr.cap")
    if ui.clamp_child_agents(999999) != 4096 or kr_cap["props"]["requested_lamps"] != 4097:
        fail("Aurora 4096 child clamp failed: " + str(kr_cap["props"]))
    bad_kr = {"type": "knight_rider", "props": {"lamps": 5, "max_width_fraction": 0.75, "wrap": False}, "children": []}
    if validate_surface({"kind": "surface", "id": "b", "title": "B", "watches": [], "commands": [], "theme_overrides": {}, "root": bad_kr})["ok"]:
        fail("expected reject > 2/3 knight_rider")
    entries = [{"kind": "bus", "peer": True, "text": "s"}, {"kind": "ai", "peer": True, "text": "Checking."}, {"kind": "tool", "peer": True, "text": "Bash: x"}]
    vis_stock = ui.filter_transcript_entries(entries, hide_mode = True, peer_talk = "show")
    if len(vis_stock) != 1 or vis_stock[0]["text"] != "Checking.":
        fail("v1.0.42 stock peer_talk=show expected AI prose only: " + str(vis_stock))
    if len(ui.filter_transcript_entries(entries, hide_mode = True, peer_talk = "fold")) != 0:
        fail("explicit fold must hide non-question peer AI prose")
    if ui.sparkline([], label = "judge_pass_%", empty_text = "—")["props"]["empty_text"] != "—":
        fail("expected empty sparkline")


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


def test_v1043_cmd_h_adjacent_ai_spacing_and_height_backfill():
    for with_growing in [False, True]:
        entries = []
        for t in range(8):
            h_p = 54.0 if with_growing or t >= 0 else 54.0
            entries.append({"id": t * 10 + 1, "kind": "person", "text": "Prompt " + str(t), "height": h_p})
            entries.append({"id": t * 10 + 2, "kind": "ai", "text": "StepA " + str(t), "height": 48.0})
            entries.append({"id": t * 10 + 3, "kind": "ai", "text": "StepB " + str(t), "height": 48.0})
            entries.append({"id": t * 10 + 4, "kind": "tool", "text": "Agent: sub " + str(t), "height": 32.0})
            entries.append({"id": t * 10 + 5, "kind": "tool", "text": "SendMessage: sub " + str(t), "height": 32.0})
            entries.append({"id": t * 10 + 6, "kind": "ai", "text": "StepC " + str(t), "height": 48.0})
            entries.append({"id": t * 10 + 7, "kind": "tool", "text": "nexus_bus_send: note " + str(t), "height": 32.0})
            entries.append({"id": t * 10 + 8, "kind": "ai", "text": "StepD " + str(t), "height": 48.0})

        grow = "Live streaming follow-up" if with_growing else ""
        on_lay = ui.layout_transcript_items(entries, hide_mode = True, growing_text = grow, column_width = 600.0)
        # Simulate unmeasured entries (height=0) in hide_mode=False backfilled from hide_mode=True!
        unmeasured = [dict(e, height = 0.0) for e in entries]
        off_lay = ui.layout_transcript_items(unmeasured, hide_mode = False, growing_text = grow, column_width = 600.0, known_layout = on_lay)
        if len(on_lay["items"]) != len(off_lay["items"]) or abs(on_lay["total_height"] - off_lay["total_height"]) > 1e-6:
            fail("v1.0.43 Cmd+H shuffled heights: " + str(on_lay["total_height"]) + " vs " + str(off_lay["total_height"]))
        for idx, it_on in enumerate(on_lay["items"]):
            it_off = off_lay["items"][idx]
            if it_on["continues_reply"] != it_off["continues_reply"] or abs(it_on["top"] - it_off["top"]) > 1e-6 or abs(it_on["bottom"] - it_off["bottom"]) > 1e-6:
                fail("v1.0.43 Cmd+H item mismatch at " + str(idx))
            if idx > 0 and it_off["kind"] == "ai" and off_lay["items"][idx - 1]["kind"] == "ai":
                if not it_off["continues_reply"] or abs(it_off["gap_above"] - 39.76) > 1e-4:
                    fail("v1.0.43 adjacent AI must use line_pitch in hide_mode=False too: " + str(it_off))
        mid = on_lay["total_height"] * 0.42
        if ui.anchor_scroll_for_hide_toggle(on_lay, off_lay, mid, 300.0, False) != mid:
            fail("v1.0.43 scrolled-up Cmd+H toggle shifted!")


def test_v1044_passive_waits_1024_defaults_and_agents_table():
    if ui.DEFAULT_MAX_SUBAGENTS != 1024 or ui.MOST_MAX_SUBAGENTS != 1024 or ui.MUSE_MOST_CAPACITY != 64 or ui.MAX_CHILD_LABELS != 1024:
        fail("v1.0.44 constants mismatch")
    # Passive waits pulse blue when credits healthy, yield to none + bubble when credits_out=True
    for sig in ui.PASSIVE_WAIT_FIELDS:
        if ui.resolve_cursor_pip({sig: True}) != "pulse_blue":
            fail("expected pulse_blue when credits healthy for " + sig)
        if ui.resolve_cursor_pip({sig: True, "credits_out": True}) != "none":
            fail("expected passive wait to yield to none when credits_out=True for " + sig)
        if not ui.shows_out_of_credits({sig: True, "credits_out": True}):
            fail("expected Out-of-credits bubble when passive wait yields for " + sig)
        if ui.resolve_cursor_pip({sig: True, "credits_out": True, "open_turn": True}) != "pulse_blue" or ui.shows_out_of_credits({sig: True, "credits_out": True, "open_turn": True}):
            fail("expected TryingIsBlue during active open_turn alongside passive wait " + sig)
    if ui.resolve_cursor_pip({"goal": "soak", "credits_out": True}) != "none" or not ui.shows_out_of_credits({"goal": "soak", "credits_out": True}):
        fail("expected /goal passive wait to yield to Out of credits")

    # 100 and 1025 (1024 default subagents + 1 root) scanner layout fits within 2/3 row width
    for fleet_n in [100, 1025]:
        kr = ui.knight_rider(lamps = fleet_n, active = True, row_width = 1200.0, key = "kr." + str(fleet_n))
        if kr["props"]["overflow_count"] <= 0 or not kr["props"]["above"] or kr["props"]["lamps"] + kr["props"]["overflow_count"] != fleet_n:
            fail("v1.0.44 large fleet knight_rider check failed for " + str(fleet_n) + ": " + str(kr["props"]))

    # /agents formatting: Antigravity family prefix + >1024 overflow + Muse Spark/Wonder + Claude short name
    if ui.short_agent_model_name("claude-opus-5-5-20261201[1m]") != "Opus 5.5":
        fail("unexpected Claude short model name")
    if ui.format_agents_table(0) != "No agents at work":
        fail("expected empty /agents line")
    agy_children = [{"model": "gemini-4-hydrogen", "effort": "high"} for _ in range(1050)]
    agy_cat = {"order": ["gemini-4-neon", "gemini-4-carbon", "gemini-4-hydrogen"], "models": {"gemini-4-neon": ["low", "medium", "high", "xhigh"]}, "default_efforts": {"gemini-4-neon": "high"}}
    agy_tbl = ui.format_agents_table(1051, 1050, "gemini", "", agy_children, agy_cat, "antigravity")
    expected_agy = "| Model | Agents | high | — |\n|:--|:-:|:-:|:-:|\n| gemini-4-hydrogen | 1024 | 1024 |  |\n| — | 26 |  | 26 |\n| gemini-4-neon | 1 | 1 |  |\n| **Total** | ==**1051**== | **1025** | **26** |"
    if agy_tbl != expected_agy:
        fail("unexpected Antigravity >1024 /agents table: " + agy_tbl)
    muse_children = [{"model": "muse-spark-1.3", "effort": "medium"} for _ in range(100)]
    muse_cat = {"order": ["muse-wonder-1.0", "muse-spark-1.3"], "models": {"muse-wonder-1.0": ["high"], "muse-spark-1.3": ["medium"]}}
    muse_tbl = ui.format_agents_table(101, 100, "", "", muse_children, muse_cat, "muse")
    expected_muse = "| Model | Agents | medium | high |\n|:--|:-:|:-:|:-:|\n| muse-spark-1.3 | 100 | 100 |  |\n| muse-wonder-1.0 | 1 |  | 1 |\n| **Total** | ==**101**== | **100** | **1** |"
    if muse_tbl != expected_muse:
        fail("unexpected Muse /agents table: " + muse_tbl)

def test_ui_dsl_rejects_nan_and_malformed_widget_trees():
    bad_kr = {"type": "knight_rider", "props": {"max_width_fraction": float("nan"), "requested_lamps": 4, "wrap": False}, "children": []}
    r_kr = validate_surface({"kind": "surface", "id": "s", "title": "S", "root": bad_kr})
    if r_kr["ok"] or "max_width_fraction" not in r_kr["error"]:
        fail("NaN max_width_fraction must be rejected by validate_surface, got: " + str(r_kr))
    bad_props = {"type": "text", "props": "not-a-dict", "children": []}
    r_props = validate_surface({"kind": "surface", "id": "s", "title": "S", "root": bad_props})
    if r_props["ok"] or "props" not in r_props["error"]:
        fail("non-dict widget props must be rejected, got: " + str(r_props))
    bad_kids = {"type": "row", "props": {}, "children": "not-a-list"}
    r_kids = validate_surface({"kind": "surface", "id": "s", "title": "S", "root": bad_kids})
    if r_kids["ok"] or "children" not in r_kids["error"]:
        fail("non-list widget children must be rejected, got: " + str(r_kids))
    bad_kids_int = {"type": "row", "props": {}, "children": 42}
    r_kids_int = validate_surface({"kind": "surface", "id": "s", "title": "S", "root": bad_kids_int})
    if r_kids_int["ok"] or "children" not in r_kids_int["error"]:
        fail("int widget children must be rejected, got: " + str(r_kids_int))
    r_no_root = validate_surface({"kind": "surface", "id": "s", "title": "S"})
    if r_no_root["ok"] or "root" not in r_no_root["error"]:
        fail("surface missing root must be rejected, got: " + str(r_no_root))
    m_nan = meter(float("nan"), 100)
    if m_nan["props"]["percent"] != 0:
        fail("meter(NaN) must clamp to 0%")
    m_inf = meter(float("inf"), 100)
    if m_inf["props"]["percent"] != 0:
        fail("meter(Inf) must clamp to 0%")
    kr_nan = resolve_knight_rider(lamps = 4, row_width = float("nan"), max_width_fraction = float("nan"))
    if kr_nan["visible_lamps"] != 4 or kr_nan["max_width_fraction"] != MAX_KNIGHT_RIDER_FRACTION:
        fail("resolve_knight_rider must survive NaN inputs cleanly")
