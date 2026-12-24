"""The window's terminal tabs, for the Prax window (app/window_prax/elements/terminal.h).

v1.0.80 is the specification: a terminal fills the window under the strip, with no prompt (src/view.cpp terminal);
Command-T opens one, Command-W closes it and keeps its shell a while, Command-Shift-T brings the newest closed back in its
place (policy/rules/client/window.star, src/terminal_undo.h); a shell that ends takes its tab with it. The shells are the
server's (docs/terminals.md, "nexus 2"), so a tab may also have to say why it shows none.
"""

load("scripts/views/theme.star", "resolve_theme")

# v1.0.80's defaults (policy/rules/client/window.star). The layer's window_keys, terminal_undo_close_seconds and
# terminal_undo_close_kept override them.
V1_KEYS = {
    "open_terminal": ["Command+T"],
    "close_tab": ["Command+W"],
    "reopen_terminal": ["Command+Shift+T", "Shift+Command+T"],
}
V1_UNDO_CLOSE_SECONDS = 600
V1_UNDO_CLOSE_KEPT = 16
# And of its text (policy/rules/config.json ui_style.terminal_size); the layer's ui_style overrides it.
V1_TERMINAL_SIZE = 21

# What a tab that shows no shell says, by the server's code (app/terminals/terminal_book.h, terminal_link.h).
PROBLEMS = {
    "restarted": "This terminal ended when nexus-server restarted.",
    "not-served": "This server runs no terminals for this window.",
    "no-host": "The server did not start this terminal; its log says why. Close this tab and open another.",
    "run-full": "This server has made all the terminals one run can; restart it.",
}
OTHER_PROBLEM = "The server did not start this terminal. Close this tab and open another."

# A shell that never started: "failed <why>".
FAILED = "failed "
FAILURES = {"no-emulator": "This server was built without terminals."}
FAILED_LINE = "The shell could not start: "

# A key held down does what it does once; the rest are the window's still, and nothing under it gets them.
HELD = [{"do": "none"}]

def _setting(layer, name, default):
    value = layer.get(name) if type(layer) == "dict" else None
    return default if value == None else value

def _keys(layer, name):
    given = _setting(layer, "window_keys", {})
    value = given.get(name) if type(given) == "dict" else None
    if value == None:
        return V1_KEYS[name]
    return [value] if type(value) == "string" else value

def _terminals(state):
    return [t for t in state.get("tabs", {}).get("tabs", []) if t.get("kind") == "terminal"]

def _facts(state, tab):
    return state.get("terminal", {}).get("tabs", {}).get(tab, {"problem": "", "ended": ""})

def selected_terminal(state):
    """The id of the selected tab when it is a terminal's, else None."""
    selected = state.get("tabs", {}).get("selected", "")
    return selected if any([t["id"] == selected for t in _terminals(state)]) else None

def problem_line(facts):
    """What the tab says in place of a shell; "" when it shows one."""
    problem = facts["problem"]
    if problem:
        return PROBLEMS.get(problem, OTHER_PROBLEM)
    ended = facts["ended"]
    if ended.startswith(FAILED):
        why = ended[len(FAILED):]
        return FAILURES.get(why, FAILED_LINE + why)
    return ""

def view(state, layer = {}):
    """Every terminal's node, the selected one shown and the others keeping what they hold; and, where the selected one
    has no shell, the line that says why. [] with no terminal."""
    resolved = resolve_theme(layer if type(layer) == "dict" else {})
    if not resolved["ok"]:
        fail("the settings layer does not resolve: " + resolved["error"])
    theme = resolved["theme"]
    fonts = _setting(layer, "ui_fonts", {})
    selected = selected_terminal(state)
    out = []
    for tab in _terminals(state):
        line = problem_line(_facts(state, tab["id"]))
        shown = tab["id"] == selected
        if shown and line:
            out.append({
                "kind": "column", "key": "terminal_problem", "flex": "fill", "justify": "center", "align": "center",
                "children": [{"kind": "label", "key": "terminal_problem_text", "text": line, "role": "body",
                              "tone": "primary", "align": "center", "wrap": "auto",
                              "ink": theme["palette"]["text2"]}],
            })
        node = {
            "kind": "terminal", "key": "terminal_" + tab["id"], "tab": tab["id"], "shown": shown and not line,
            "focus": shown and not line and state.get("menu", {}).get("open", "") == "" and
                     state.get("modal", {}).get("open", "") == "",
            "size": _setting(_setting(layer, "ui_style", {}), "terminal_size", V1_TERMINAL_SIZE),
            "background": theme["palette"]["bg0"], "flex": "fill", "min_height": 0,
        }
        if fonts.get("mono"):
            node["family"] = fonts["mono"]
        out.append(node)
    return out

def _next_after(state, tab):
    """The tab selected when Command-W closes `tab`: the terminal before it, else the one after it, else the tab shown
    before (v1: src/view.cpp CloseTab)."""
    ids = [t["id"] for t in _terminals(state)]
    at = ids.index(tab) if tab in ids else -1
    if at > 0:
        return ids[at - 1]
    return ids[1] if at == 0 and len(ids) > 1 else _shown_before(state)

def _shown_before(state):
    return state.get("terminal", {}).get("before", "")

def _close(state, tab, to, seconds, kept):
    actions = []
    if to and state["tabs"]["selected"] == tab:
        actions.append({"do": "select_tab", "id": to})
    return actions + [{"do": "close_terminal", "id": tab, "keep_seconds": seconds, "keep_most": kept}]

def event(state, event, layer = {}):
    """What the terminals' keys do, and a shell's end; [] for another's event."""
    kind = event["kind"]
    if kind == "terminal_ended":
        # A shell that ended takes its tab with it; one that never started leaves its tab to say why.
        # The tab shown before it shows again (v1: Model::remove_at).
        return [] if event["ended"].startswith(FAILED) else _close(state, event["tab"], _shown_before(state), 0, 0)
    if kind != "key":
        return []
    chord = event["chord"]
    if chord in _keys(layer, "reopen_terminal"):
        return HELD if event["repeat"] else [{"do": "reopen_terminal"}]
    if chord in _keys(layer, "open_terminal"):
        return HELD if event["repeat"] else [{"do": "open_terminal"}]
    tab = selected_terminal(state)
    if tab != None and chord in _keys(layer, "close_tab"):
        return HELD if event["repeat"] else _close(state, tab, _next_after(state, tab), _setting(layer, "terminal_undo_close_seconds", V1_UNDO_CLOSE_SECONDS),
                      _setting(layer, "terminal_undo_close_kept", V1_UNDO_CLOSE_KEPT))
    return []

_TEST = {
    "tabs": {"tabs": [{"id": "1", "kind": "ai"}, {"id": "7", "kind": "terminal"}, {"id": "8", "kind": "terminal"}],
             "selected": "8"},
    "terminal": {"served": True, "tabs": {"7": {"problem": "", "ended": ""}, "8": {"problem": "", "ended": ""}}},
}

def _with(problem, ended):
    state = dict(_TEST)
    state["terminal"] = {"served": True, "tabs": {"8": {"problem": problem, "ended": ended}}}
    return state

def test_only_the_selected_terminal_shows():
    nodes = view(_TEST)
    if [(n["key"], n["shown"], n["focus"]) for n in nodes] != [("terminal_7", False, False), ("terminal_8", True, True)]:
        fail("each terminal keeps its node, and the selected one shows")
    if nodes[1]["size"] != 21 or view({"tabs": {"tabs": [], "selected": ""}}) != []:
        fail("v1's size, and nothing without a terminal")
    if view(_TEST, {"ui_fonts": {"mono": "Menlo"}})[1]["family"] != "Menlo":
        fail("the layer's monospaced family")

def test_a_tab_without_a_shell_says_why():
    nodes = view(_with("restarted", ""))
    if nodes[1]["children"][0]["text"] != PROBLEMS["restarted"] or nodes[2]["shown"]:
        fail("the line stands in place of the terminal")
    if problem_line({"problem": "", "ended": "failed no-emulator"}) != FAILURES["no-emulator"]:
        fail("a shell that never started")
    if problem_line({"problem": "", "ended": "exit 0"}) != "":
        fail("one that ended has its screen still")

def _key(chord, repeat = False):
    return {"kind": "key", "chord": chord, "repeat": repeat}

def test_keys():
    if event(_TEST, _key("Command+T")) != [{"do": "open_terminal"}] or event(_TEST, _key("Command+T", True)) != HELD:
        fail("Command-T opens one a press")
    if event(_TEST, _key("Command+W")) != [{"do": "select_tab", "id": "7"},
                                           {"do": "close_terminal", "id": "8", "keep_seconds": 600, "keep_most": 16}]:
        fail("Command-W closes the selected terminal, and its neighbour is selected")
    if event(_TEST, _key("Command+W"), {"terminal_undo_close_seconds": 0})[1]["keep_seconds"] != 0:
        fail("the layer says how long a shell is kept")
    alone = dict(_TEST)
    alone["tabs"] = {"tabs": _TEST["tabs"]["tabs"][:2], "selected": "7"}
    alone["terminal"] = {"served": True, "before": "1", "tabs": _TEST["terminal"]["tabs"]}
    if event(alone, _key("Command+W"))[0] != {"do": "select_tab", "id": "1"}:
        fail("the last terminal gives way to the tab shown before it")
    if event(_TEST, _key("Shift+Command+T", True)) != HELD or event(_TEST, _key("Command+W", True)) != HELD:
        fail("a key held down goes no further")
    if event(_TEST, _key("Shift+Command+T")) != [{"do": "reopen_terminal"}]:
        fail("Command-Shift-T brings one back")
    on_ai = dict(_TEST)
    on_ai["tabs"] = {"tabs": _TEST["tabs"]["tabs"], "selected": "1"}
    if event(on_ai, _key("Command+W")) != []:
        fail("an AI's tab is not a terminal's to close")
    if event(_TEST, _key("Control+N"), {"window_keys": {"open_terminal": "Control+N"}}) != [{"do": "open_terminal"}]:
        fail("a person binds another key")

def test_a_shell_that_ended_takes_its_tab():
    ended = {"kind": "terminal_ended", "key": "terminal_7", "tab": "7", "ended": "exit 0"}
    if event(_TEST, ended) != [{"do": "close_terminal", "id": "7", "keep_seconds": 0, "keep_most": 0}]:
        fail("its tab closes, and the selection stays")
    of_two = dict(_TEST)
    of_two["terminal"] = {"served": True, "before": "1", "tabs": _TEST["terminal"]["tabs"]}
    if event(of_two, dict(ended, tab = "8"))[0] != {"do": "select_tab", "id": "1"}:
        fail("the tab shown before the one that ended shows, not its neighbour")
    if event(_TEST, dict(ended, ended = "failed no-emulator")) != []:
        fail("one that never started says why")
