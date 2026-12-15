"""Game Layer S1: Declarative Engine->Game UI surface prelude (32 semantic primitives)."""

load("testing.star", "assert_eq", "assert_fails", "assert_false", "assert_true")

_VALID_TONES = ("default", "neutral", "accent", "good", "warn", "danger")
_VALID_CURSOR_STATES = ("pulse", "grey", "red", "outline", "none")

UI_TOKENS = {
    "bg": "#0b0f17",
    "surface": "#121826",
    "surface_raised": "#182032",
    "border": "#273248",
    "fg": "#e5ecf6",
    "fg_muted": "#9aa7bd",
    "accent": "#58a6ff",
    "good": "#3fb950",
    "warn": "#d29922",
    "danger": "#f85149",
    "cursor.running_blue": "#3b82f6",
    "cursor.grey": "#6b7280",
    "cursor.down_red": "#ef4444",
    "cursor.outline": "#93c5fd",
    "radius.sm": 4,
    "radius.md": 8,
    "radius.lg": 12,
    "space.xs": 4,
    "space.sm": 8,
    "space.md": 12,
    "space.lg": 16,
    "tab.height": 52,
    "tab.tab_height": 42,
}

def _has_ctrl(s):
    for ch in s.elems():
        if ch < " " or ch == "\u007f":
            return True
    return False

def _require_ident(val, what):
    if type(val) != "string" or not val or _has_ctrl(val):
        fail(what + " requires non-empty string without control chars")
    return val

def _require_seq(val, what):
    if type(val) not in ("list", "tuple"):
        fail(what + " must be a list or tuple")
    return list(val)

def _require_dict(val, what):
    if type(val) != "dict":
        fail(what + " must be a dict")
    return dict(val)

def _check_tone(tone):
    if type(tone) != "string" or tone not in _VALID_TONES:
        fail("invalid ui tone '" + str(tone) + "'")
    return tone

def _merge_props(base, extra):
    if extra == None or extra == {}:
        return base
    if type(extra) != "dict":
        fail("ui props must be a dict")
    out = dict(base)
    for k, v in extra.items():
        out[k] = v
    return out

def _node(
        kind,
        key = None,
        tone = "default",
        label = None,
        value = None,
        disabled = False,
        open = False,
        checked = False,
        virtualized = False,
        monospace = False,
        selectable = False,
        follow_tail = False,
        multiline = False,
        metric_a = 0.0,
        metric_b = 0.0,
        action = None,
        props = {},
        children = []):
    _check_tone(tone)
    _require_dict(props, "ui node props")
    if type(children) not in ("list", "tuple"):
        fail("ui node children must be a list or tuple")
    return {
        "kind": kind,
        "key": key,
        "tone": tone,
        "label": label,
        "value": value,
        "disabled": bool(disabled),
        "open": bool(open),
        "checked": bool(checked),
        "virtualized": bool(virtualized),
        "monospace": bool(monospace),
        "selectable": bool(selectable),
        "follow_tail": bool(follow_tail),
        "multiline": bool(multiline),
        "metric_a": metric_a,
        "metric_b": metric_b,
        "action": action,
        "props": dict(props),
        "children": [c for c in children if c != None],
    }

# ---------------------------------------------------------------------------
# Responsive ctx.viewport helpers
# ---------------------------------------------------------------------------

def viewport_width(ctx, default_width = 1280):
    fallback = default_width if (type(default_width) in ("int", "float") and not (type(default_width) == "float" and str(default_width).lower() in ("nan", "inf", "-inf", "+inf")) and default_width > 0) else 1280
    if type(ctx) != "dict":
        return fallback
    vp = ctx.get("viewport")
    if type(vp) != "dict":
        return fallback
    w = vp.get("width")
    if type(w) not in ("int", "float") or (type(w) == "float" and str(w).lower() in ("nan", "inf", "-inf", "+inf")) or w <= 0:
        return fallback
    return w

def viewport_class(ctx):
    w = viewport_width(ctx)
    if w >= 1024:
        return "desktop"
    if w >= 640:
        return "tablet"
    return "phone"

def is_desktop(ctx):
    return viewport_class(ctx) == "desktop"

def is_tablet(ctx):
    return viewport_class(ctx) == "tablet"

def is_phone(ctx):
    return viewport_class(ctx) == "phone"

def responsive(ctx, desktop = None, tablet = None, phone = None):
    cls = viewport_class(ctx)
    if cls == "phone":
        return phone if phone != None else (tablet if tablet != None else desktop)
    if cls == "tablet":
        return tablet if tablet != None else desktop
    return desktop

# ---------------------------------------------------------------------------
# Surface, Command, and Action descriptors
# ---------------------------------------------------------------------------

def surface(
        id,
        root,
        title = "",
        watches = [],
        commands = [],
        local_defaults = {},
        tokens = {}):
    _require_ident(id, "ui.surface id")
    if type(root) != "dict":
        fail("ui.surface requires dict root node")
    return {
        "_nexus_type": "surface",
        "id": id,
        "title": title,
        "watches": _require_seq(watches, "ui.surface watches"),
        "commands": _require_seq(commands, "ui.surface commands"),
        "local_defaults": _require_dict(local_defaults, "ui.surface local_defaults"),
        "tokens": _require_dict(tokens, "ui.surface tokens"),
        "root": root,
    }

def command(
        id,
        title,
        handler,
        shortcut = "",
        palette = True,
        capability = "",
        confirm = None,
        trace_action = ""):
    _require_ident(id, "ui.command id")
    _require_ident(handler, "ui.command handler")
    return {
        "id": id,
        "title": title,
        "handler": handler,
        "shortcut": shortcut,
        "palette": bool(palette),
        "capability": capability,
        "confirm": confirm,
        "trace_action": trace_action,
    }

def action(target, args = None, confirm = None):
    _require_ident(target, "ui.action target")
    return {
        "kind": "command",
        "target": target,
        "payload": args,
        "confirm": confirm,
    }

def set_local(state_key, value, confirm = None):
    _require_ident(state_key, "ui.set_local state_key")
    return {
        "kind": "set_local",
        "target": state_key,
        "payload": value,
        "confirm": confirm,
    }

# ---------------------------------------------------------------------------
# Layout & Chrome Widgets (12)
# ---------------------------------------------------------------------------

def column(children = [], key = None, tone = "default", gap = 8, padding = 0, props = {}):
    return _node(
        "column",
        key = key,
        tone = tone,
        props = _merge_props({"gap": gap, "padding": padding}, props),
        children = children,
    )

def row(children = [], key = None, tone = "default", gap = 8, padding = 0, align = "center", props = {}):
    return _node(
        "row",
        key = key,
        tone = tone,
        props = _merge_props({"gap": gap, "padding": padding, "align": align}, props),
        children = children,
    )

def stack(children = [], key = None, tone = "default", props = {}):
    return _node("stack", key = key, tone = tone, props = props, children = children)

def split(
        first,
        second,
        ratio = 0.5,
        vertical = False,
        min_ratio = 0.15,
        max_ratio = 0.85,
        key = None,
        props = {}):
    return _node(
        "split",
        key = key,
        metric_a = ratio,
        props = _merge_props(
            {"vertical": bool(vertical), "min_ratio": min_ratio, "max_ratio": max_ratio},
            props,
        ),
        children = [first, second],
    )

def grid(children = [], columns = 2, gap = 8, key = None, tone = "default", props = {}):
    return _node(
        "grid",
        key = key,
        tone = tone,
        metric_a = columns,
        metric_b = gap,
        props = _merge_props({"columns": columns, "gap": gap}, props),
        children = children,
    )

def scroll(children = [], row_height = 28.0, virtualized = True, key = None, tone = "default", props = {}):
    return _node(
        "scroll",
        key = key,
        tone = tone,
        virtualized = virtualized,
        metric_a = row_height,
        props = _merge_props({"row_height": row_height}, props),
        children = children,
    )

def card(title = None, children = [], key = None, tone = "default", action = None, props = {}):
    return _node(
        "card",
        key = key,
        tone = tone,
        label = title,
        action = action,
        props = props,
        children = children,
    )

def section(title = None, children = [], key = None, tone = "default", props = {}):
    return _node("section", key = key, tone = tone, label = title, props = props, children = children)

def collapsible(title, children = [], open = False, key = None, tone = "default", props = {}):
    return _node(
        "collapsible",
        key = key,
        tone = tone,
        label = title,
        open = open,
        props = props,
        children = children,
    )

def tabs(tabs = [], active = None, children = [], key = None, tone = "default", props = {}):
    return _node(
        "tabs",
        key = key,
        tone = tone,
        value = active,
        props = _merge_props({"tabs": _require_seq(tabs, "ui.tabs tabs")}, props),
        children = children,
    )

def modal(title, children = [], open = True, key = None, tone = "default", props = {}):
    return _node(
        "modal",
        key = key,
        tone = tone,
        label = title,
        open = open,
        props = props,
        children = children,
    )

def toolbar(children = [], key = None, tone = "default", props = {}):
    return _node("toolbar", key = key, tone = tone, props = props, children = children)

# ---------------------------------------------------------------------------
# Content & Data Widgets (7)
# ---------------------------------------------------------------------------

def text(value, label = None, key = None, tone = "default", monospace = False, selectable = False, props = {}):
    return _node(
        "text",
        key = key,
        tone = tone,
        label = label,
        value = value,
        monospace = monospace,
        selectable = selectable,
        props = props,
    )

def badge(label, value = None, key = None, tone = "neutral", action = None, props = {}):
    return _node("badge", key = key, tone = tone, label = label, value = value, action = action, props = props)

def markdown(value, key = None, tone = "default", selectable = True, props = {}):
    return _node("markdown", key = key, tone = tone, value = value, selectable = selectable, props = props)

def code_diff(diff_text = "", before = "", after = "", language = "diff", key = None, monospace = True, props = {}):
    return _node(
        "code_diff",
        key = key,
        value = diff_text,
        monospace = monospace,
        props = _merge_props({"before": before, "after": after, "language": language}, props),
    )

def kv_list(items = [], key = None, tone = "default", props = {}):
    return _node(
        "kv_list",
        key = key,
        tone = tone,
        props = _merge_props({"items": _require_seq(items, "ui.kv_list items")}, props),
    )

def data_table(
        columns = [],
        rows = [],
        key = None,
        sort_column = "",
        sort_descending = False,
        filter_text = "",
        virtualized = True,
        row_height = 28.0,
        on_select = None,
        tone = "default",
        props = {}):
    return _node(
        "data_table",
        key = key,
        tone = tone,
        virtualized = virtualized,
        metric_a = row_height,
        action = on_select,
        props = _merge_props(
            {
                "columns": _require_seq(columns, "ui.data_table columns"),
                "rows": _require_seq(rows, "ui.data_table rows"),
                "sort_column": sort_column,
                "sort_descending": bool(sort_descending),
                "filter_text": filter_text,
                "row_height": row_height,
            },
            props,
        ),
    )

def empty_state(title, description = "", action = None, key = None, tone = "neutral", props = {}):
    return _node(
        "empty_state",
        key = key,
        tone = tone,
        label = title,
        value = description,
        action = action,
        props = props,
    )

# ---------------------------------------------------------------------------
# Telemetry & Embedded Slots (7)
# ---------------------------------------------------------------------------

def cursor_pip(state = "pulse", label = None, pulse_hz = 1.5, key = None, tone = "default", props = {}):
    if type(state) != "string" or state not in _VALID_CURSOR_STATES:
        fail("invalid cursor_pip state '" + str(state) + "'")
    return _node(
        "cursor_pip",
        key = key,
        tone = tone,
        label = label,
        value = state,
        metric_a = pulse_hz,
        props = props,
    )

def knight_rider(active = 1, lamps = 5, label = None, key = None, tone = "accent", props = {}):
    return _node(
        "knight_rider",
        key = key,
        tone = tone,
        label = label,
        metric_a = active,
        metric_b = lamps,
        props = props,
    )

def meter(value = 0.0, max_value = 100.0, label = None, key = None, tone = "accent", props = {}):
    return _node(
        "meter",
        key = key,
        tone = tone,
        label = label,
        metric_a = value,
        metric_b = max_value,
        props = props,
    )

def sparkline(series = [], min_value = 0.0, max_value = 0.0, label = None, key = None, tone = "accent", props = {}):
    return _node(
        "sparkline",
        key = key,
        tone = tone,
        label = label,
        metric_a = min_value,
        metric_b = max_value,
        props = _merge_props({"series": _require_seq(series, "ui.sparkline series")}, props),
    )

def log_stream(lines = [], follow_tail = True, key = None, monospace = True, tone = "default", props = {}):
    return _node(
        "log_stream",
        key = key,
        tone = tone,
        follow_tail = follow_tail,
        monospace = monospace,
        props = _merge_props({"lines": _require_seq(lines, "ui.log_stream lines")}, props),
    )

def terminal_slot(session_id, label = None, key = None, active = True, tone = "default", props = {}):
    return _node(
        "terminal_slot",
        key = key,
        tone = tone,
        label = label,
        value = session_id,
        open = active,
        props = props,
    )

def composer(
        placeholder = "",
        value = "",
        queued = False,
        attachments = [],
        submit_action = None,
        key = None,
        multiline = True,
        tone = "default",
        props = {}):
    return _node(
        "composer",
        key = key,
        tone = tone,
        value = value,
        open = queued,
        multiline = multiline,
        action = submit_action,
        props = _merge_props(
            {
                "placeholder": placeholder,
                "queued": bool(queued),
                "attachments": _require_seq(attachments, "ui.composer attachments"),
            },
            props,
        ),
    )

# ---------------------------------------------------------------------------
# Interactive Controls (6)
# ---------------------------------------------------------------------------

def button(label, action = None, key = None, tone = "default", disabled = False, props = {}):
    return _node(
        "button",
        key = key,
        tone = tone,
        label = label,
        action = action,
        disabled = disabled,
        props = props,
    )

def toggle(label, checked = False, action = None, key = None, tone = "default", disabled = False, props = {}):
    return _node(
        "toggle",
        key = key,
        tone = tone,
        label = label,
        checked = checked,
        action = action,
        disabled = disabled,
        props = props,
    )

def segmented(options = [], value = "", action = None, key = None, tone = "default", disabled = False, props = {}):
    return _node(
        "segmented",
        key = key,
        tone = tone,
        value = value,
        action = action,
        disabled = disabled,
        props = _merge_props({"options": _require_seq(options, "ui.segmented options")}, props),
    )

def select(options = [], value = "", label = None, action = None, key = None, tone = "default", disabled = False, props = {}):
    return _node(
        "select",
        key = key,
        tone = tone,
        label = label,
        value = value,
        action = action,
        disabled = disabled,
        props = _merge_props({"options": _require_seq(options, "ui.select options")}, props),
    )

def text_input(
        value = "",
        placeholder = "",
        label = None,
        action = None,
        key = None,
        multiline = False,
        monospace = False,
        disabled = False,
        tone = "default",
        props = {}):
    return _node(
        "text_input",
        key = key,
        tone = tone,
        label = label,
        value = value,
        action = action,
        multiline = multiline,
        monospace = monospace,
        disabled = disabled,
        props = _merge_props({"placeholder": placeholder}, props),
    )

def search_input(value = "", placeholder = "Filter...", label = None, action = None, key = None, disabled = False, tone = "default", props = {}):
    return _node(
        "search_input",
        key = key,
        tone = tone,
        label = label,
        value = value,
        action = action,
        disabled = disabled,
        props = _merge_props({"placeholder": placeholder}, props),
    )

ui = struct(
    tokens = UI_TOKENS,
    viewport_width = viewport_width,
    viewport_class = viewport_class,
    is_desktop = is_desktop,
    is_tablet = is_tablet,
    is_phone = is_phone,
    responsive = responsive,
    surface = surface,
    command = command,
    action = action,
    set_local = set_local,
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

# ---------------------------------------------------------------------------
# Self-tests (run automatically by A13 bundle compile gate)
# ---------------------------------------------------------------------------

def test_ui_all_32_widgets_and_surface():
    s = ui.surface(
        id = "test.workbench",
        title = "Workbench",
        watches = ["sprint/cards/", "fleet/machines/"],
        commands = [
            ui.command(
                id = "sprint.land",
                title = "Land Card",
                handler = "on_land",
                shortcut = "Cmd+Return",
                capability = "store_txn",
                trace_action = "land_card",
            ),
        ],
        local_defaults = {"filter": ""},
        root = ui.column([
            ui.toolbar([
                ui.search_input(key = "filter", value = ""),
                ui.segmented(options = ["All", "Ready"], value = "All", key = "seg"),
                ui.select(options = ["vision", "mini-m5"], value = "vision", key = "host"),
                ui.toggle("Auto", checked = True, key = "auto"),
                ui.button("Land", action = ui.action("sprint.land", args = {"id": "c1"}), tone = "good"),
            ]),
            ui.tabs(
                tabs = ["Board", "Diff"],
                active = "Board",
                key = "tabs",
                children = [
                    ui.split(
                        ui.card(
                            title = "Live",
                            children = [
                                ui.row([
                                    ui.cursor_pip(state = "pulse", label = "Emma"),
                                    ui.knight_rider(active = 3, lamps = 5),
                                    ui.badge("OK", tone = "good"),
                                ]),
                                ui.meter(value = 75, max_value = 100, label = "Coverage"),
                                ui.sparkline(series = [1, 2, 4, 3]),
                                ui.text("Ready", monospace = True),
                                ui.markdown("**Clean**"),
                                ui.kv_list(items = [{"k": "head", "v": "abc123"}]),
                                ui.data_table(columns = ["id", "title"], rows = [["c1", "UI"]], key = "tbl"),
                                ui.collapsible("Logs", children = [ui.log_stream(["boot ok"], key = "logs")]),
                                ui.empty_state("No alerts"),
                            ],
                        ),
                        ui.stack([
                            ui.section("Terminal", [ui.terminal_slot("term-1", key = "term")]),
                            ui.scroll([ui.grid([ui.code_diff(diff_text = "+ok")], columns = 1)]),
                            ui.composer(placeholder = "Queue...", queued = True, key = "comp"),
                            ui.text_input(key = "notes", value = ""),
                        ]),
                        ratio = 0.6,
                        key = "main_split",
                    ),
                ],
            ),
            ui.modal("Confirm", [ui.button("OK", action = ui.set_local("modal_open", False))], open = False),
        ]),
    )
    assert_eq(s["id"], "test.workbench")
    assert_eq(len(s["watches"]), 2)
    assert_eq(len(s["commands"]), 1)

def test_ui_responsive_and_validation():
    assert_eq(ui.viewport_class({"viewport": {"width": 1440}}), "desktop")
    assert_true(ui.is_desktop({"viewport": {"width": 1440}}))
    assert_eq(ui.viewport_class({"viewport": {"width": 800}}), "tablet")
    assert_true(ui.is_tablet({"viewport": {"width": 800}}))
    assert_eq(ui.viewport_class({"viewport": {"width": 400}}), "phone")
    assert_true(ui.is_phone({"viewport": {"width": 400}}))
    assert_eq(ui.responsive({"viewport": {"width": 400}}, desktop = 3, tablet = 2, phone = 1), 1)
    assert_false(ui.is_phone({}))
    assert_fails(lambda: ui.badge("X", tone = "bogus"), "invalid ui tone")
    assert_fails(lambda: ui.badge("X", tone = []), "invalid ui tone")
    assert_fails(lambda: ui.cursor_pip(state = "purple"), "invalid cursor_pip state")
    assert_fails(lambda: ui.cursor_pip(state = []), "invalid cursor_pip state")
    assert_eq(ui.viewport_class({"viewport": {"width": "800"}}), "desktop")
    assert_eq(ui.viewport_class({"viewport": {"width": True}}), "desktop")
    assert_eq(ui.viewport_class({"viewport": {"width": float("nan")}}), "desktop")
    assert_fails(lambda: ui.column("abc"), "list or tuple")
    assert_fails(lambda: ui.column([], props = "bad"), "must be a dict")
    assert_fails(lambda: ui.action("bad\nid"), "control chars")
    assert_fails(lambda: ui.surface(123, ui.column([])), "non-empty string")
    assert_fails(lambda: ui.segmented(options = "abc"), "list or tuple")
